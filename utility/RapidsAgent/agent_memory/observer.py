"""Local-only read-only observer. Explicit demo or JDBC. Never falls back."""
import argparse
import json
import os
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit,parse_qs
from .config import JdbcConfig
from .jdbc import JdbcBridgeClient
from .run_tags import observe_run
from .service import AgentMemoryService, IdentityScope

ROOT = Path(__file__).resolve().parents[1]
SQL = """SELECT event_id,agent_id,memory_space_id,event_type,created_at_ns,payload_json
FROM am_outbox_event WHERE tenant_id=? AND user_id=?"""
def recent(db,tenant,user,agent=""):
    for value in (tenant,user,agent):
        if "'" in value or "\\" in value:
            raise ValueError("Identifier contains a quote or backslash")
    args=(tenant,user)
    sql=SQL
    if agent:
        sql+=" AND agent_id=?"
        args+=(agent,)
    rows=db.query(sql+" ORDER BY created_at_ns DESC,event_id DESC LIMIT 200",args)
    events=[]
    for eid,aid,space,kind,ns,payload in rows:
        try:
            tag=json.loads(payload).get("_ramf_run",{})
        except (ValueError,TypeError,AttributeError):
            tag={}
        if not isinstance(tag,dict):
            tag={}
        safe={k:v[:253] for k,v in tag.items() if k in ("run","pod","namespace","uid") and isinstance(v,str)}
        events.append(dict(id=eid,agent=aid,space=space,event=kind,ms=int(ns)//1000000,**safe))
    return events

SE_DRIVER_JAR="vendor/se/rapidsse-jdbc-2.0.1.jar"

def spool_options():
    """Connection properties that let the driver run INSERT as a LOAD on native RapidsSE.

    RapidsSE has no INSERT statement. RAPIDS_SE_SPOOL_DIR names a directory that this process
    and the RapidsSE node both see; RAPIDS_SE_SPOOL_SERVER_DIR is the node's path of it when
    that differs (a volume mounted at another path)."""
    local=os.getenv("RAPIDS_SE_SPOOL_DIR","")
    if not local:
        return ""
    remote=os.getenv("RAPIDS_SE_SPOOL_SERVER_DIR","") or local
    for path in (local,remote):
        if any(c in path for c in "'\"\\&?\n"):
            raise ValueError("Spool directory path contains an unsupported character")
    if not os.path.isdir(local) or not os.access(local,os.W_OK):
        raise ValueError("RAPIDS_SE_SPOOL_DIR is not a writable directory: "+local)
    return "?insertspooldir='"+local+"'&insertspoolserverdir='"+remote+"'"

def jdbc():
    url=os.environ["RAPIDS_JDBC_URL"]
    if not url.startswith("jdbc:se:") or "@" in url or "password" in url.lower():
        raise ValueError("Expected jdbc:se:// endpoint without embedded credentials")
    if "?" in url:
        raise ValueError("Set driver options through RAPIDS_SE_SPOOL_DIR, not in the URL")
    url+=spool_options()
    return JdbcBridgeClient(JdbcConfig(url,Path(os.getenv("RAPIDS_JDBC_JAR",ROOT/SE_DRIVER_JAR)).resolve(),
        os.getenv("RAPIDS_JDBC_CLASS","auto"),"RAPIDS_JDBC_USER","RAPIDS_JDBC_PASSWORD","java",ROOT/"java/build/classes"))

def check_write_path(db):
    """Proves that the RapidsSE node can read files this process puts in the spool directory.

    Loads an empty file into the event table: nothing is written, and the node reports
    EC_INVALID_FILE when it cannot see the directory."""
    local=os.getenv("RAPIDS_SE_SPOOL_DIR","")
    if not local:
        return None
    remote=os.getenv("RAPIDS_SE_SPOOL_SERVER_DIR","") or local
    import uuid
    name="ramf-probe-"+uuid.uuid4().hex+".tbl"
    probe=Path(local)/name
    probe.write_bytes(b"")
    try:
        db.execute('load am_outbox_event "'+remote.rstrip("/")+"/"+name+'" <field_delimiter> = "|"')
    finally:
        probe.unlink(missing_ok=True)
    return remote

def worker(service,name,idx):
    from tests.helpers import unit_vector
    identity=IdentityScope("demo","operator",name,"shared")
    service.create_instance(identity)
    for n in range(60):  # bounded fixture to cap temporary disk use
        try:
            with observe_run(service,identity,pod=name+"-demo",namespace="simulation",uid="demo-"+str(idx)):
                time.sleep(.35+idx*.2)
                service.put_memory(identity,"synthetic sample",unit_vector(idx))
                time.sleep(1.1)
                if idx==2 and n%3==0:
                    raise ArithmeticError("controlled test failure")
        except ArithmeticError:
            pass
        time.sleep(2+idx)

def serve(db,tenant,user,mode,port):
    page=(ROOT/"observer.html").read_bytes()
    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*args):
            pass
        def do_GET(self):
            if self.headers.get("Host") not in ("localhost:"+str(port),"127.0.0.1:"+str(port)):
                return self.send_error(403)
            req=urlsplit(self.path)
            if req.path=="/":
                data,mime=page,"text/html"
            elif req.path=="/events":
                agent=parse_qs(req.query).get("agent",[""])[0]
                try:
                    events=recent(db,tenant,user,agent)
                except ValueError:
                    return self.send_error(400,"Invalid agent filter")
                except Exception:
                    return self.send_error(503,"Event query failed")
                data=json.dumps(dict(mode=mode,events=events)).encode()
                mime="application/json"
            else:
                return self.send_error(404)
            self.send_response(200)
            self.send_header("Content-Type",mime+"; charset=utf-8")
            self.send_header("Cache-Control","no-store")
            self.send_header("X-Frame-Options","DENY")
            self.send_header("Content-Length",str(len(data)))
            self.end_headers()
            self.wfile.write(data)
    with ThreadingHTTPServer(("127.0.0.1",port),Handler) as server:
        print(mode,"http://127.0.0.1:"+str(port),flush=True)
        server.serve_forever()

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("mode",choices=["demo","jdbc","check"])
    ap.add_argument("--port",default=8791,type=int)
    args=ap.parse_args()
    if args.mode=="demo":
        from tests.helpers import make_config
        with tempfile.TemporaryDirectory() as tmp:
            service=AgentMemoryService(str(make_config(Path(tmp))))
            for i,name in enumerate(("planner","retriever","reviewer")):
                threading.Thread(target=worker,args=(service,name,i),daemon=True).start()
            serve(service.metadata.sql,"demo","operator","SQLite · simulated tasks",args.port)
    else:
        tenant,user=os.environ["RAMF_TENANT_ID"],os.environ["RAMF_USER_ID"]
        if not tenant or not user:
            raise ValueError("Select a tenant and user")
        with jdbc() as db:
            rows=recent(db,tenant,user)
            print("JDBC outbox SELECT passed. Visible events:",len(rows),flush=True)
            seen=check_write_path(db)
            print("Event write path: "+("node reads the spool directory as "+seen if seen else
                  "not configured (set RAPIDS_SE_SPOOL_DIR to let this process write events to native RapidsSE)"),flush=True)
            if args.mode=="jdbc":
                serve(db,tenant,user,"JDBC · "+os.environ["RAPIDS_JDBC_URL"].split(":")[1],args.port)

if __name__=="__main__":
    main()
