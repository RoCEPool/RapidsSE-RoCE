# Deploying the metadata database + RAGSSD

## 1. Metadata database

Deploy the metadata database first. This package starts at the JDBC boundary; it neither installs nor replaces the database's own deployment.

## 2. Recommended topology

```text
Metadata database cluster
  └── JDBC endpoint
        │
Agent Memory Runtime node (Python + Java bridge)
        │
        ├── NVMe SSD0/.agent-memory/data
        ├── NVMe SSD1/.agent-memory/data
        └── Agent/RAG application
```

A development environment can use one runtime node; Phase 2 multi-user tests still use a shared metadata database cluster and one logical memory instance per user. Tenants under strict regulation can be isolated physically with their own database or cluster, SSD volumes and config profile, without a change to the core.

## 3. Prerequisites

- Linux with Python 3.10 or later.
- A Java 17 JDK; the installer can try to install it on APT/DNF/Zypper systems.
- A running metadata database instance or cluster.
- The RapidsSE JDBC driver is bundled (vendor/se/rapidsse-jdbc-2.0.1.jar); the site supplies a `jdbc:se://HOST:PORT` URL and credentials.
- A database user with the least permission that can create, read and update the seven `am_` tables.
- One or more formatted and mounted SSDs; never pass a raw device such as `/dev/nvme...`.
- A site consumer command that follows `GPU_DELIVERY_PROVIDER_PROTOCOL.md`.

## 4. Deploying the runtime (V0.7.1)

Copy the non-secret site facts to a site profile and put the credentials in a 0600 file:

```bash
sudo install -d -m 700 /etc/rapids-agent-memory /run/secrets
sudo cp configs/one-click-site-profile.example.json /etc/rapids-agent-memory/site-profile.json
sudo cp configs/one-click-secrets.example.env /run/secrets/rapids-agent-memory.env
sudo chmod 600 /etc/rapids-agent-memory/site-profile.json /run/secrets/rapids-agent-memory.env
# edit both: site URL, mount points, consumer path, database user and password

sudo -E ./install.sh --yes \
  --profile /etc/rapids-agent-memory/site-profile.json \
  --secrets-file /run/secrets/rapids-agent-memory.env
```

`sudo -E ./install.sh` alone also works: it scans first and then asks at most three questions, usually two (mode and final confirmation). Missing real dependencies return `BLOCKED`; simulation is never installed instead.

Check only, without changing the host:

```bash
sudo -E ./install.sh --mode real --dry-run \
  --profile /etc/rapids-agent-memory/site-profile.json \
  --secrets-file /run/secrets/rapids-agent-memory.env
```

The parameter-by-parameter entry is `install-advanced.sh`. With parameters only:

```bash
export RAPIDS_JDBC_USER='agent_memory_user'
export RAPIDS_JDBC_PASSWORD='read-from-secret-manager'

sudo -E ./install.sh --mode real --yes \
  --ssd /mnt/nvme0 --ssd /mnt/nvme1 --replicas 2 \
  --jdbc-url 'jdbc:se://host:9123' \
  --gpu-consumer /usr/local/libexec/rapids-agent-memory/site-gpu-consumer
```

The installer creates:

- `/opt/rapids-agent-memory`: the program.
- `/etc/rapids-agent-memory/config.json`: the real config, without passwords.
- `/etc/rapids-agent-memory/ragssd.json`: the SSD ObjectFS config.
- `/usr/local/bin/amctl`: the CLI with the default config.
- `/etc/rapids-agent-memory/install-state.json`: installation and safety state.
- `/etc/rapids-agent-memory/runtime.env`: run credentials, 0600, created by default.

By default the database credentials and both RMDP keys go into the root-only `runtime.env`; config, state and reports record only paths and variable names. Where policy forbids keeping them on the host, add `--no-persist-secrets` and inject the four variables on every run of `amctl` or the Python service from a secret manager, a systemd EnvironmentFile or a container secret. Missing RMDP keys are generated as two different 256-bit keys; the database user and password are never guessed or generated.

## 5. DDL compatibility

The default schema is `sql/001_agent_memory_schema.sql`. It uses `VARCHAR/BIGINT/INTEGER/DOUBLE PRECISION`, composite primary keys and standard `?` parameters. If the site's version does not support `IF NOT EXISTS` or the index syntax:

1. Copy the SQL file to a site schema profile.
2. Change only DDL types and index syntax, not table names, fields or the four isolation keys.
3. Let the DBA apply the schema.
4. Install with `--no-schema-init`.

RapidsSE itself has no UPDATE or DELETE, so it cannot serve as this metadata database; it serves the observation events (see `START_HERE.md`).

## 6. Site check

```bash
export RAPIDS_JDBC_USER='agent_memory_user'
export RAPIDS_JDBC_PASSWORD='read-from-secret-manager'
amctl health
amctl --tenant t1 --user u1 --agent assistant --space personal create-instance
```

A real config must return:

```text
execution_mode=real
metadata_provider=jdbc
object_store_provider=ragssd
runtime_dependency_contract.status=READY
rapids_vectordb_enabled=false
delivery.provider=external_gpu_evidence
acceptance_claim=REAL_EVIDENCE_REQUIRED_FOR_SSD_DRAM_HBM_GPU_CLAIM
```

A config with SQLite, simulation, no JDBC driver, unavailable RAGSSD, a wrong provider name, no real consumer command or no raw GPU evidence cannot enter real acceptance. Losing a required provider at run time returns `DEPENDENCY_BLOCKED`; when both are back, `DEPENDENCY_RECOVERED` is recorded and queued jobs go on through the same state machine.
