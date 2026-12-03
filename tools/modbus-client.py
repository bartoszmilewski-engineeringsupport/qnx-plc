#!/usr/bin/env python3
"""A tiny Modbus TCP client for plc-modbus. Python 3 standard library only.

  modbus-client.py HOST status            the whole map, readable
  modbus-client.py HOST start|stop        press START or STOP (command coils)
  modbus-client.py HOST read-ir ADDR QTY  input registers (also read-hr,
                                          read-di, read-coils)
  modbus-client.py HOST check             protocol checks, PASS/FAIL

Options: -p PORT (default 502), -u UNIT (default 1).

plc-modbus is read-only unless started with -W: START and STOP then answer
exception 01. `check` presses STOP and START, so it expects a server started
with -W (as the boot image does), whose -A list includes this machine, and
a PLC in control with a 10 ms scan.
"""
import argparse
import socket
import struct
import sys
import time

COIL_START, COIL_STOP = 100, 101
STATES = {0: "STOPPED", 1: "RUNNING", 2: "FAULT", 0xFFFF: "-"}
FAULTS = {0: "none", 1: "e-stop", 2: "motor M1", 3: "jam at infeed", 4: "jam at outfeed",
          5: "I/O lost", 6: "motor M2", 0xFFFF: "-"}
SAFE = {0: "PLC in control", 1: "no controller", 2: "controller closed",
        3: "controller timed out", 0xFFFF: "I/O manager gone"}
DI_NAMES = ["Start PB", "Stop PB (NC)", "E-stop (NC)", "M1 feedback",
            "PE infeed", "PE outfeed", "Next area ready", "M2 feedback"]
DQ_NAMES = ["M1 run", "Lamp running", "Lamp fault", "Infeed release", "M2 run"]
AI_NAMES = ["C1 speed mm/s", "Totes on belt", "Infeed queue", "Delivered", "C2 speed mm/s"]


class ModbusError(Exception):
    def __init__(self, fc, code):
        super().__init__("exception %02d on function %d" % (code, fc))
        self.code = code


class Client:
    def __init__(self, host, port=502, unit=1, timeout=3.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.unit = unit
        self.tid = 0

    def close(self):
        self.sock.close()

    def _recv(self, n):
        data = b""
        while len(data) < n:
            chunk = self.sock.recv(n - len(data))
            if not chunk:
                raise ConnectionError("server closed the connection")
            data += chunk
        return data

    def raw(self, pdu):
        """Send one PDU, return the response PDU (exceptions included)."""
        self.tid = (self.tid + 1) & 0xFFFF
        self.sock.sendall(struct.pack(">HHHB", self.tid, 0, len(pdu) + 1, self.unit) + pdu)
        tid, proto, length, unit = struct.unpack(">HHHB", self._recv(7))
        body = self._recv(length - 1)
        if tid != self.tid or proto != 0 or unit != self.unit:
            raise ConnectionError("bad response header")
        return body

    def call(self, pdu):
        body = self.raw(pdu)
        if body[0] & 0x80:
            raise ModbusError(body[0] & 0x7F, body[1])
        return body

    def read_bits(self, fc, addr, qty):
        body = self.call(struct.pack(">BHH", fc, addr, qty))
        return [(body[2 + i // 8] >> (i % 8)) & 1 for i in range(qty)]

    def read_regs(self, fc, addr, qty):
        body = self.call(struct.pack(">BHH", fc, addr, qty))
        return list(struct.unpack(">%dH" % qty, body[2:2 + 2 * qty]))

    def write_coil(self, addr, on):
        return self.call(struct.pack(">BHH", 5, addr, 0xFF00 if on else 0))


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


def status(c):
    ir = c.read_regs(4, 0, 33)
    st = ir[0]
    print("status      I/O manager %s, PLC %s, field %s, scan stats %s" % (
        "up" if st & 1 else "DOWN", "in control" if st & 2 else "NOT in control",
        "OK" if st & 4 else "not OK", "valid" if st & 8 else "none"))
    print("PLC state   %s   fault: %s   (%s)" % (
        STATES.get(ir[1], ir[1]), FAULTS.get(ir[2], ir[2]), SAFE.get(ir[3], ir[3])))
    if st & 1:
        di = c.read_bits(2, 0, 32)
        dq = c.read_bits(1, 0, 32)
        print("inputs      " + "  ".join("%s=%d" % (n, di[i]) for i, n in enumerate(DI_NAMES)))
        print("outputs     " + "  ".join("%s=%d" % (n, dq[i]) for i, n in enumerate(DQ_NAMES)))
        print("analog in   " + "  ".join("%s=%d" % (n, s16(ir[4 + i])) for i, n in enumerate(AI_NAMES)))
    print("scan        period %d us, last window: min %+d max %+d mean %+d sd %d us, "
          "late %d, missed %d" % (ir[20], s16(ir[21]), s16(ir[22]), s16(ir[23]), s16(ir[24]),
                                  ir[25], ir[26]))
    print("I/O         avg %d us, max %d us; scans %d; safe trips %d" % (
        ir[27], ir[28], (ir[29] << 16) | ir[30], (ir[31] << 16) | ir[32]))


def check(c):
    results = []

    def t(name, ok):
        results.append(ok)
        print("%s  %s" % ("PASS" if ok else "FAIL", name))

    def exc(pdu):
        body = c.raw(pdu)
        return body[1] if body[0] & 0x80 else 0

    # Writing OFF to START presses nothing; a read-only server answers 01.
    writable = exc(struct.pack(">BHH", 5, COIL_START, 0)) == 0
    t("command coils writable (plc-modbus -W)", writable)
    if not writable:
        print("      the server is read-only: start plc-modbus with -W for these checks")

    ir = c.read_regs(4, 0, 33)
    t("read all 33 input registers", len(ir) == 33)
    t("FC3 reads the same map", c.read_regs(3, 0, 4)[0] == c.read_regs(4, 0, 1)[0])
    t("I/O manager up and PLC in control", ir[0] & 3 == 3)
    t("scan period is 10 ms", ir[20] == 10000)
    t("read 32 discrete inputs", len(c.read_bits(2, 0, 32)) == 32)
    t("command coils read back as 0", c.read_bits(1, COIL_START, 2) == [0, 0])
    t("unknown function -> 01", exc(struct.pack(">BHH", 0x06, 0, 1)) == 1)
    t("write multiple registers -> 01", exc(struct.pack(">BHHBH", 0x10, 0, 1, 2, 1)) == 1)
    t("quantity 0 -> 03", exc(struct.pack(">BHH", 4, 0, 0)) == 3)
    t("quantity 126 -> 03", exc(struct.pack(">BHH", 4, 0, 126)) == 3)
    t("register 33 -> 02", exc(struct.pack(">BHH", 4, 33, 1)) == 2)
    t("discrete input 32 -> 02", exc(struct.pack(">BHH", 2, 31, 2)) == 2)
    t("writing an output coil -> 02", exc(struct.pack(">BHH", 5, 0, 0xFF00)) == 2)
    t("coil value 0x1234 -> 03", exc(struct.pack(">BHH", 5, COIL_START, 0x1234)) == 3)
    t("FC15 byte count mismatch -> 03", exc(struct.pack(">BHHBBB", 15, COIL_START, 2, 2, 1, 0)) == 3)

    if writable:   # a read-only server would answer each of these with 01
        c.write_coil(COIL_STOP, True)
        time.sleep(1.0)
        t("STOP over Modbus -> PLC not RUNNING", c.read_regs(4, 1, 1)[0] != 1)
        c.call(struct.pack(">BHHBB", 15, COIL_START, 2, 1, 3))   # START and STOP at once
        time.sleep(1.0)
        t("START + STOP in one request -> only STOP", c.read_regs(4, 1, 1)[0] != 1)
        for _ in range(2):   # from FAULT, the first START only acknowledges
            c.call(struct.pack(">BHHBB", 15, COIL_START, 1, 1, 1))   # START through FC15
            time.sleep(1.0)
            if c.read_regs(4, 1, 1)[0] == 1:
                break
        t("START over Modbus (FC15) -> PLC RUNNING", c.read_regs(4, 1, 1)[0] == 1)
        t("run lamp output on (coil 1)", c.read_bits(1, 1, 1) == [1])
        t("START released by itself (DI0 = 0)", c.read_bits(2, 0, 1) == [0])

    # Two requests in one TCP segment: both answered, in order.
    c.tid = (c.tid + 1) & 0xFFFF
    a = struct.pack(">HHHBBHH", c.tid, 0, 6, c.unit, 4, 20, 1)
    b = struct.pack(">HHHBBHH", c.tid + 1, 0, 6, c.unit, 4, 0, 1)
    c.sock.sendall(a + b)
    r1 = c._recv(11)
    r2 = c._recv(11)
    c.tid = (c.tid + 1) & 0xFFFF
    t("pipelined requests answered in order",
      struct.unpack(">H", r1[:2])[0] + 1 == struct.unpack(">H", r2[:2])[0]
      and struct.unpack(">H", r1[9:11])[0] == 10000)

    # A request that never completes: the server drops it after 5 s.
    slow = socket.create_connection(c.sock.getpeername(), timeout=10)
    slow.sendall(bytes([0, 1, 0]))
    t0 = time.time()
    try:
        gone = slow.recv(1) == b""
    except OSError:
        gone = True
    slow.close()
    t("incomplete request dropped after ~5 s (%.1f s)" % (time.time() - t0),
      gone and 4.5 < time.time() - t0 < 8)

    # The same, one byte a second: each byte is activity, but the request
    # must still be whole within 5 s of its first byte.
    slow = socket.create_connection(c.sock.getpeername(), timeout=1.0)
    t0 = time.time()
    gone = False
    for b in bytes([0, 1, 0, 0, 0, 254]) + bytes(20):   # 254 more bytes announced
        try:
            slow.sendall(bytes([b]))
            if slow.recv(1) == b"":
                gone = True
                break
        except socket.timeout:
            continue
        except OSError:
            gone = True
            break
    slow.close()
    t("request trickled 1 byte/s dropped after ~5 s (%.1f s)" % (time.time() - t0),
      gone and 4.5 < time.time() - t0 < 9)
    t("the other client still served", c.read_regs(4, 20, 1)[0] == 10000)

    failed = results.count(False)
    print("%d checks, %d failed" % (len(results), failed))
    return 1 if failed else 0


def main():
    ap = argparse.ArgumentParser(description="Modbus TCP client for plc-modbus")
    ap.add_argument("host")
    ap.add_argument("cmd", choices=["status", "start", "stop", "read-ir", "read-hr", "read-di",
                                    "read-coils", "check"])
    ap.add_argument("args", nargs="*", type=int)
    ap.add_argument("-p", "--port", type=int, default=502)
    ap.add_argument("-u", "--unit", type=int, default=1)
    a = ap.parse_args()

    c = Client(a.host, a.port, a.unit)
    try:
        if a.cmd == "status":
            status(c)
        elif a.cmd in ("start", "stop"):
            c.write_coil(COIL_START if a.cmd == "start" else COIL_STOP, True)
            print("%s pressed" % a.cmd.upper())
        elif a.cmd == "check":
            return check(c)
        else:
            addr = a.args[0] if len(a.args) > 0 else 0
            qty = a.args[1] if len(a.args) > 1 else 1
            fc = {"read-coils": 1, "read-di": 2, "read-hr": 3, "read-ir": 4}[a.cmd]
            vals = c.read_bits(fc, addr, qty) if fc <= 2 else c.read_regs(fc, addr, qty)
            for i, v in enumerate(vals):
                print("%5d  %d" % (addr + i, v))
    except ModbusError as e:
        print("error: %s" % e)
        if e.code == 1 and a.cmd in ("start", "stop"):
            print("plc-modbus is read-only: start it with -W to take START and STOP")
        return 1
    finally:
        c.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
