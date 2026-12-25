# Deploying and accepting the real RAGSSD file system

The complete `ragssd/` data plane is part of the package: sharded metadata, append-only packs, striping and replicas, a POSIX namespace, a FUSE adapter, context prefetch, a capacity model and the `ragssdctl` command. It is not a test stub; `configs/ragssd.real.template.json` and the installer both use `execution.mode=real`.

## Installing with one command

The operating system must have partitioned, formatted and mounted the SSDs. The installer only creates `.ragssd` under mounted directories; it never runs `mkfs`, `wipefs`, partitioning or raw mounts:

```bash
sudo ./install-ragssd.sh \
  --install-root /opt/ragssd \
  --volume /mnt/nvme0 \
  --volume /mnt/nvme1 \
  --replicas 2

/opt/ragssd/bin/ragssdctl health
```

Each `--volume` must be a different mounted file system, otherwise the installer fails closed. For a functional check on one disk pass a single volume and `--replicas 1`; that does not accept replicas or failover.

## Standard POSIX mount

A FUSE mount needs `/dev/fuse` on Linux plus `pyfuse3` and `trio`:

```bash
mkdir -p /mnt/ragssd
/opt/ragssd/bin/ragssdctl mount /mnt/ragssd --foreground
```

Without `/dev/fuse` or these packages, record `BLOCKED_ENVIRONMENT`; tests of the ObjectFS Python API may not be passed off as a real FUSE mount.

## Real acceptance without simulation

```bash
python3 tools/run_ragssd_real_acceptance.py --work-root /mnt/nvme0/ragssd-acceptance
python3 tools/validate_release_real.py
```

It really writes to the mounted file system and covers initialisation, directories/files/rename/xattr, 40 concurrent objects of 128K to 1M, ObjectIDs, checksums, blocking on a lost volume, recovery, consistency after a restart, logical pack length against physical EOF, the CLI and a capacity model for hundreds of millions of files. The report is `results/actual/ragssd_real_acceptance.json`, with the actual device, file system type, config snapshot and run directory.

## Boundary with the metadata database

RAGSSD can check its own file system independently, but the production service starts only with both `jdbc + ragssd` READY. Without a JDBC endpoint, driver and credentials the acceptance of the whole platform stays `NOT_RUN/BLOCKED_EXTERNAL_DEPENDENCY`. SEFS will use the same ObjectStore provider interface and cannot replace RAGSSD at the startup check today.
