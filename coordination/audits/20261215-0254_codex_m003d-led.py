"""M003-D. Cliente 9P2000 de bancada. Por padrão só lê."""
import argparse
import ipaddress
import re
import socket
import struct
import time


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def string(data):
    return struct.pack("<H", len(data)) + data


def run(sock, args):
    tag = 0

    def rpc(kind, body):
        nonlocal tag
        tag = 65535 if kind == 100 else (tag + 1) % 65535
        deadline = time.monotonic() + 2

        def receive(n):
            data = bytearray()
            while len(data) < n:
                left = deadline - time.monotonic()
                check(left > 0, "timeout")
                sock.settimeout(left)
                chunk = sock.recv(n - len(data))
                check(chunk, "EOF")
                data.extend(chunk)
            return bytes(data)

        sock.settimeout(2)
        sock.sendall(struct.pack("<IBH", len(body)+7, kind, tag) + body)
        size, typ, got = struct.unpack("<IBH", receive(7))
        check(7 <= size <= 4096 and got == tag, "cabeçalho")
        reply = receive(size-7)
        check(typ == kind+1, (kind, typ, reply[:100]))
        return reply

    version = struct.pack("<I", 4096) + string(b"9P2000")
    check(rpc(100, version) == version, "Rversion")
    attach = struct.pack("<II", 1, 0xffffffff) + string(b"bench") + string(b"")
    check(len(rpc(104, attach)) == 13, "Rattach")
    paths = ["version", "status", "gpio/led_requested", "gpio/led_applied", "gpio/led"]
    if args.ciclo:
        paths.append("gpio/led")
    for fid, path in enumerate(paths, 2):
        names = path.encode().split(b"/")
        walk = struct.pack("<IIH", 1, fid, len(names)) + b"".join(map(string, names))
        r = rpc(110, walk)
        check(len(r) == 2+13*len(names) and r[:2] == struct.pack("<H", len(names)), path)
        check(len(rpc(112, struct.pack("<IB", fid, int(fid == 7)))) == 17, path)

    def read(fid):
        data = rpc(116, struct.pack("<IQI", fid, 0, 512))
        check(len(data) <= 516 and data[:4] == struct.pack("<I", len(data)-4), "Rread")
        return data[4:].decode("ascii")

    v = read(2)
    print(repr(v), flush=True)
    fw, sdk = ("host-harness", "POSIX") if args.sim else ("m003d-0", "ESP-IDF v5.5.6")
    check(v.splitlines() == ["embedded-9p esp32 "+fw, "protocol=9P2000 msize=4096 fids=64",
                             "sdk="+sdk], "versão inesperada")

    def snapshot(value, count):
        for _ in range(10):
            status = read(3)
            print(repr(status), flush=True)
            check(len(status) == 96 and status.endswith("\n"), "formato de status")
            fields = status[:-1].split(" ")
            check(len(fields) == 9 and re.fullmatch(r"up=[0-9]{8}s", fields[0]), "status")
            check(fields[4] != "out=I", "saída isolada")
            check(fields[4] in ("out=U", "out=P"), "saída indisponível")
            check(fields[1] == f"led_req={value}" and fields[3] == "led_cnf=?" and
                  fields[5:] == ["btn=0" if args.sim else "btn=?", f"wr_ok={count:06d}",
                                 "wr_bad=000000", "ap_rej=000000"], "estado")
            if fields[2] == f"led_app={value}" and fields[4] == "out=U":
                break
            check(count and fields[2] == ("led_app=?" if count == 1 else "led_app=1"),
                  "aplicação inesperada")
            time.sleep(.05)
        else:
            raise ValueError("aplicação pendente")
        values = [read(i) for i in (4, 5, 6)]
        print(dict(zip(paths[2:5], values)), flush=True)
        check(values == [value+"\n", value+"\n", "?\n"], "leituras divergentes")

    snapshot("?", 0)
    if args.ciclo:
        for count, value in enumerate("10", 1):
            print("Comando", value, flush=True)
            body = struct.pack("<IQI", 7, 0, 2) + value.encode() + b"\n"
            check(rpc(118, body) == struct.pack("<I", 2), "Rwrite")
            snapshot(value, count)
            if count == 1:
                time.sleep(3)
                snapshot("1", 1)  # revalidar antes de OFF
    # O encerramento da conexão libera todos os FIDs.


if __name__ == "__main__":
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("ip", type=ipaddress.IPv4Address)
    parser.add_argument("--sim", type=int, metavar="PORTA_LOCAL")
    parser.add_argument("--ciclo", action="store_true", help="envia 1 e depois 0")
    args = parser.parse_args()
    try:
        if args.sim is not None:
            check(str(args.ip) == "127.0.0.1" and 1 <= args.sim <= 65535, "simulação")
        else:
            check(not args.ip.is_loopback and not args.ip.is_multicast and
                  not args.ip.is_unspecified, "IP da placa")
        with socket.create_connection((str(args.ip), args.sim or 5640), 2) as sock:
            run(sock, args)
    except (OSError, ValueError, KeyboardInterrupt) as error:
        raise SystemExit(f"PARAR ({error}). Desligamento não garantido. Não repetir.")
