#!/usr/bin/env python3
"""Build the per-gateway NVS partition (identity, broker URI, TLS certs).

The gateway ID must equal the CN of its client certificate (Mosquitto
use_identity_as_username + ACL pattern).

Example:
  ../server/tools/gen_certs.sh gateway gw-f1-a01          # creates certs/gw-f1-a01.{crt,key}
  python make_gw_nvs.py --gw-id gw-f1-a01 --site site1 \
      --uri mqtts://rtls-mqtt.factory.local:8883 \
      --ca ../server/certs/ca.crt --cert ../server/certs/gw-f1-a01.crt \
      --key ../server/certs/gw-f1-a01.key --out gw-f1-a01_nvs.bin
  esptool.py --chip esp32 write_flash 0x9000 gw-f1-a01_nvs.bin

Requires ESP-IDF environment (uses $IDF_PATH nvs_partition_gen.py) or
`pip install esp-idf-nvs-partition-gen`.
"""
import argparse
import os
import subprocess
import sys
import tempfile

NVS_SIZE = 0x5000  # must match ../partitions.csv (Arduino layout)


def cn_of(cert_path: str) -> str | None:
    try:
        out = subprocess.run(["openssl", "x509", "-noout", "-subject", "-nameopt", "multiline",
                              "-in", cert_path], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("commonName"):
            return line.split("=", 1)[1].strip()
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--gw-id", required=True)
    ap.add_argument("--site", default="site1")
    ap.add_argument("--uri", required=True)
    ap.add_argument("--ntp", default="pool.ntp.org")
    ap.add_argument("--ca", required=True)
    ap.add_argument("--cert", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    cn = cn_of(a.cert)
    if cn is not None and cn != a.gw_id:
        print(f"ERROR: certificate CN '{cn}' != gw-id '{a.gw_id}'", file=sys.stderr)
        return 1
    for p in (a.ca, a.cert, a.key):
        if os.path.getsize(p) > 3900:
            print(f"ERROR: {p} exceeds NVS string limit (4000 B); use EC keys", file=sys.stderr)
            return 1

    rows = [
        "key,type,encoding,value",
        "gwcfg,namespace,,",
        f"gw_id,data,string,{a.gw_id}",
        f"site,data,string,{a.site}",
        f"mqtt_uri,data,string,{a.uri}",
        f"ntp,data,string,{a.ntp}",
        f"ca,file,string,{os.path.abspath(a.ca)}",
        f"cert,file,string,{os.path.abspath(a.cert)}",
        f"key,file,string,{os.path.abspath(a.key)}",
    ]
    with tempfile.NamedTemporaryFile("w", suffix=".csv", delete=False) as f:
        f.write("\n".join(rows) + "\n")
        csv_path = f.name

    idf = os.environ.get("IDF_PATH")
    if idf:
        gen = [sys.executable, os.path.join(idf, "components", "nvs_flash", "nvs_partition_generator",
                                            "nvs_partition_gen.py")]
    else:
        gen = [sys.executable, "-m", "esp_idf_nvs_partition_gen"]
    cmd = gen + ["generate", csv_path, a.out, hex(NVS_SIZE)]
    print(" ".join(cmd))
    try:
        subprocess.run(cmd, check=True)
    finally:
        os.unlink(csv_path)
    print(f"OK -> {a.out}  (flash at 0x9000)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
