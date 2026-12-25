from urllib.request import urlopen
from urllib.error import HTTPError,URLError
import json,time,os,subprocess
p=subprocess.Popen(['bash','fleet.sh','demo','--port','8897'],env=dict(os.environ,RAMF_USER_ID='U17'))
try:
    u='http://127.0.0.1:8897/'
    for i in range(150):
        try:
            d=json.load(urlopen(u+'fleet'))
            break
        except URLError:time.sleep(.2)
    else:raise TimeoutError()
    assert list(d['roster'])==['U17'] and {r[1] for r in d['events']}=={'U17'}
    assert len({r[2] for r in d['events']})==5
    try:urlopen(u+'fleet?user=U01')
    except HTTPError as e:assert e.code==404
    else:raise AssertionError()
    print('PASS personal scope HTTP')
finally:p.terminate();p.wait()
