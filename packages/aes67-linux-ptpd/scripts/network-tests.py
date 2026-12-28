#!/usr/bin/env python3
"""The daemon against real programs, on a network of its own.

    sudo scripts/network-tests.py BUILD_FOLDER [--soak SECONDS] [--only NAME] [--no-skips]

Four network namespaces on a bridge, all with the machine's one clock: what a
slave measures there should be next to nothing. ptp4l (linuxptp) is the other
master and the slave, and never moves the clock (free_running). Everything on
the wire is read on the bridge and every Announce is checked. With netdevsim in
the kernel, TestPhcClock is run on two simulated PTP clocks as well.

Wants root, ptp4l, ip, tc and Python 3.12. It leaves the logs in /run.
"""

import argparse
import contextlib
import itertools
import json
import os
import signal
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from collections.abc import Callable, Iterator
from pathlib import Path

PREFIX = "ptpdtest-"
HOSTS = ("a", "b", "c")
SYNC, DELAY_REQ, FOLLOW_UP, DELAY_RESP, ANNOUNCE = 0x0, 0x1, 0x8, 0x9, 0xB


class Failure(Exception):
    """A check that did not hold."""


class Skipped(Exception):
    """A test that this machine cannot run."""


def check(holds: bool, what: str) -> None:
    if not holds:
        raise Failure(what)


def run(*command: str, quiet: bool = False) -> None:
    subprocess.run(
        command, check=not quiet, stderr=subprocess.DEVNULL if quiet else None, timeout=60
    )


def ip(*arguments: str, quiet: bool = False) -> None:
    run("ip", *arguments, quiet=quiet)


def inside(host: str, *command: str) -> list[str]:
    return ["ip", "netns", "exec", PREFIX + host, *command]


@contextlib.contextmanager
def namespace(host: str) -> Iterator[None]:
    """This thread in the network of a host. A socket stays where it was opened."""
    with open("/proc/self/ns/net", "rb") as home, open(f"/run/netns/{PREFIX}{host}", "rb") as there:
        os.setns(there.fileno(), os.CLONE_NEWNET)
        try:
            yield
        finally:
            os.setns(home.fileno(), os.CLONE_NEWNET)


def raw_socket(host: str, interface: str, protocol: int = 0) -> socket.socket:
    with namespace(host):
        raw = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, protocol)
        raw.bind((interface, 0))
        return raw


class Message:
    """One PTP message as it went over the bridge."""

    def __init__(self, at: float, payload: bytes) -> None:
        self.at = at
        self.type = payload[0] & 0x0F
        self.version = payload[1]
        self.flags = struct.unpack_from("!H", payload, 6)[0]
        self.length = struct.unpack_from("!H", payload, 2)[0]
        self.source = payload[20:28].hex(":")
        self.sequence = struct.unpack_from("!H", payload, 30)[0]
        self.log_interval = struct.unpack_from("!b", payload, 33)[0]
        self.size = len(payload)
        if self.type == ANNOUNCE and len(payload) >= 64:
            self.priority1, self.clock_class = payload[47], payload[48]
            self.grandmaster = payload[53:61].hex(":")
            self.steps_removed = struct.unpack_from("!H", payload, 61)[0]


class Sniffer:
    """Everything of PTP that crosses the bridge."""

    def __init__(self) -> None:
        self.messages: list[Message] = []
        self.socket = raw_socket("hub", "br0", socket.htons(3))
        self.socket.settimeout(0.5)
        self.running = True
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self) -> None:
        while self.running:
            try:
                frame = self.socket.recv(2048)
            except TimeoutError:
                continue
            if len(frame) < 14 + 20 + 8 + 34 or frame[12:14] != b"\x08\x00" or frame[23] != 17:
                continue
            udp = 14 + (frame[14] & 0x0F) * 4
            port = struct.unpack_from("!H", frame, udp + 2)[0]
            length = struct.unpack_from("!H", frame, udp + 4)[0]
            if port in (319, 320):
                self.messages.append(Message(time.monotonic(), frame[udp + 8 : udp + length]))

    def since(self, start: float, source: str = "", kind: int = -1) -> list[Message]:
        return [
            m
            for m in list(self.messages)
            if m.at >= start and source in ("", m.source) and kind in (-1, m.type)
        ]

    def close(self) -> None:
        self.running = False
        self.thread.join()
        self.socket.close()


class Bench:
    """The network and the programs running on it."""

    def __init__(self, build: Path, folder: Path) -> None:
        self.build = build
        self.folder = folder
        self.processes: list[subprocess.Popen[bytes]] = []
        self.count = 0
        ip("netns", "add", PREFIX + "hub")
        self.hub("ip", "link", "add", "br0", "type", "bridge", "mcast_snooping", "0")
        self.hub("ip", "link", "set", "br0", "up", "promisc", "on")
        for number, host in enumerate(HOSTS, start=1):
            ip("netns", "add", PREFIX + host)
            self.hub("ip", "link", "add", f"port-{host}", "type", "veth", "peer", "name", "eth0",
                     "netns", PREFIX + host)
            self.hub("ip", "link", "set", f"port-{host}", "master", "br0", "up")
            self.on(host, "ip", "link", "set", "eth0", "address", f"02:00:00:00:00:0{number}")
            self.on(host, "ip", "address", "add", f"10.67.0.{number}/24", "dev", "eth0")
            self.on(host, "ip", "link", "set", "eth0", "up")
        self.sniffer = Sniffer()
        time.sleep(1)

    def on(self, host: str, *command: str) -> None:
        run(*inside(host, *command))

    def hub(self, *command: str) -> None:
        self.on("hub", *command)

    @staticmethod
    def identity(host: str) -> str:
        return f"02:00:00:ff:fe:00:00:0{HOSTS.index(host) + 1}"

    def start(self, host: str, *command: str) -> "Program":
        self.count += 1
        log = self.folder / f"{self.count}-{host}-{Path(command[0]).name}.log"
        with log.open("wb") as output:
            process = subprocess.Popen(
                inside(host, *command), stdout=output, stderr=subprocess.STDOUT
            )
        self.processes.append(process)
        return Program(process, log)

    def daemon(self, host: str, *options: str) -> "Daemon":
        status = self.folder / f"{host}.json"
        status.unlink(missing_ok=True)
        program = self.start(
            host, str(self.build / "aes67-ptpd"), "--interface", "eth0",
            "--allow-software-timestamps", "--status-file", str(status), *options,
        )
        return Daemon(program.process, program.log, status)

    def ptp4l(self, host: str, **settings: str) -> "Program":
        """linuxptp, which here never touches the clock of the machine.

        Without a configuration file, and with its sockets where they are by
        default: the one of Ubuntu may not open a file in the folder of the tests.
        """
        # freq_est_interval: a free running ptp4l prints once in each of them.
        values = {
            "time_stamping": "software", "free_running": "1", "summary_interval": "-3",
            "freq_est_interval": "0",
            "logAnnounceInterval": "0", "logSyncInterval": "-3", "logMinDelayReqInterval": "-3",
            "tx_timestamp_timeout": "50", "uds_address": f"/run/ptp4l-{PREFIX}{self.count}",
            "uds_ro_address": f"/run/ptp4lro-{PREFIX}{self.count}", **settings,
        }
        options = [f"--{key}={value}" for key, value in values.items()]
        return self.start(host, "ptp4l", *options, "-i", "eth0", "-m")

    def stop_all(self) -> None:
        for process in self.processes:
            stop(process)
        self.processes.clear()

    def close(self) -> None:
        self.stop_all()
        self.sniffer.close()


def stop(process: subprocess.Popen[bytes]) -> int:
    if process.poll() is None:
        process.send_signal(signal.SIGTERM)
        try:
            process.wait(5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    return process.returncode


class Program:
    def __init__(self, process: subprocess.Popen[bytes], log: Path) -> None:
        self.process = process
        self.log = log

    def text(self) -> str:
        return self.log.read_text(errors="replace")

    def stop(self) -> int:
        return stop(self.process)

    def measured(self) -> list[tuple[int, int]]:
        """ptp4l's own (offset, path delay) in ns, one per line of its log."""
        found = []
        for line in self.text().splitlines():
            words = line.split()
            if "master" in words and "offset" in words and "delay" in words:
                found.append((int(words[words.index("offset") + 1]), int(words[-1])))
        return found


class Daemon(Program):
    def __init__(self, process: subprocess.Popen[bytes], log: Path, status: Path) -> None:
        super().__init__(process, log)
        self.status_path = status

    def status(self) -> dict:
        try:
            return json.loads(self.status_path.read_text())
        except FileNotFoundError:
            return {"role": ""}

    def wait_for(self, role: str, seconds: float) -> float:
        start = time.monotonic()
        while self.status()["role"] != role:
            check(time.monotonic() - start < seconds, f"not {role} after {seconds} s: {self.log}")
            time.sleep(0.05)
        return time.monotonic() - start


def sane(messages: list[Message], priority1: int, log_announce: int = 0,
         clock_class: int = 248) -> None:
    """Whether everything one of our masters sent is what it should have sent."""
    announces = [m for m in messages if m.type == ANNOUNCE]
    check(bool(announces), "no Announce")
    for m in messages:
        check(m.version == 2, f"version octet {m.version:#x}")
        # Two-step in the Sync, and never ptpTimescale.
        check(m.flags == (0x0200 if m.type == SYNC else 0), f"flags {m.flags:#06x} in {m.type:#x}")
        check(m.size == m.length, f"messageLength {m.length} in {m.size} octets")
    for m in announces:
        check(m.grandmaster == m.source, "an Announce of another grandmaster")
        check(m.priority1 == priority1, f"priority1 {m.priority1}")
        check(m.clock_class == clock_class, f"clockClass {m.clock_class}")
        check(m.steps_removed == 0, "stepsRemoved")
        check(m.log_interval == log_announce, f"logAnnounceInterval {m.log_interval}")
    pending = None
    for m in messages:
        if m.type == SYNC:
            pending = m.sequence
        elif m.type == FOLLOW_UP and pending is not None:
            check(m.sequence == pending, "a Follow_Up that is not of the last Sync")


def contiguous(messages: list[Message], kind: int) -> None:
    numbers = [m.sequence for m in messages if m.type == kind]
    for before, after in itertools.pairwise(numbers):
        check(after == (before + 1) % 65536, f"sequence {before} and then {after}")


def slave_measures(slave: Program, at_least: int, within_ns: int) -> str:
    found = slave.measured()[2:]
    check(len(found) >= at_least, f"{len(found)} measurements: {slave.log}")
    # Of the same clock: 37 s here would be an Announce that says TAI and is UTC.
    offset = statistics.median(o for o, _ in found)
    spread = statistics.median(abs(o - offset) for o, _ in found)
    delay = statistics.median(d for _, d in found)
    check(abs(offset) < within_ns, f"offset {offset} ns")
    check(0 < delay < within_ns * 4, f"path delay {delay} ns")
    return f"{len(found)} measurements, offset {offset:.0f} ns, spread {spread:.0f}, delay {delay:.0f}"


def test_start(bench: Bench) -> str:
    """What is wrong with the interface is said, and no option is offered for it."""
    program = str(bench.build / "aes67-ptpd")
    bench.on("b", "ip", "address", "flush", "dev", "eth0")
    for host, interface, why in (("a", "nosuch0", "no interface called nosuch0"),
                                 ("b", "eth0", "eth0 has no IPv4 address")):
        for options in ((), ("--allow-software-timestamps",)):
            daemon = bench.start(host, program, "--interface", interface, *options)
            check(daemon.process.wait(5) == 1, f"exit code {daemon.process.returncode}")
            said = daemon.text().splitlines()
            check(len(said) == 1 and why in said[0] and "software" not in said[0], f"{said}")
    # Here nothing but the clock is missing, and there is an option for that.
    daemon = bench.start("a", program, "--interface", "eth0")
    check(daemon.process.wait(5) == 1, f"exit code {daemon.process.returncode}")
    check("--allow-software-timestamps" in daemon.text(), daemon.text())
    return "three ways not to start, each with its reason"


def test_slave(bench: Bench) -> str:
    """ptp4l follows it: as it comes (PTP 2.1), and as PTP 2.0."""
    start = time.monotonic()
    daemon = bench.daemon("a")
    first = bench.ptp4l("b", slaveOnly="1")
    second = bench.ptp4l("c", slaveOnly="1", ptp_minor_version="0")
    time.sleep(20)
    results = [slave_measures(s, 8, 50_000) for s in (first, second)]
    counted = daemon.status()["messages"]
    check(counted["delayResp"] > 100, f"delayResp {counted}")
    check(counted["syncWithoutFollowUp"] == 0, f"{counted}")
    ours = bench.sniffer.since(start, bench.identity("a"))
    check(ours[0].at - start >= 3, "sent before it had listened")
    sane(ours, 128)
    for kind in (SYNC, FOLLOW_UP, ANNOUNCE):
        contiguous(ours, kind)
    return " | ".join(results)


def test_locked_class(bench: Bench) -> str:
    """ptp4l follows it with the class it has when locked, 13.

    There is no pulse here to lock to: the bridge puts the 13 into its
    Announce, and the rest is as the daemon sends it.
    """
    bench.hub("tc", "qdisc", "add", "dev", "port-a", "clsact")
    # Octets from the IP header, of 20: UDP 8, then the message. An Announce is
    # type 11, and has the class in its octet 48.
    bench.hub("tc", "filter", "add", "dev", "port-a", "ingress", "protocol", "ip", "u32",
              "match", "ip", "dport", "320", "0xffff", "match", "u8", "0x0b", "0x0f", "at", "28",
              "action", "pedit", "munge", "offset", "76", "u8", "set", "13", "pipe",
              "action", "csum", "udp")
    start = time.monotonic()
    bench.daemon("a")
    slave = bench.ptp4l("b", slaveOnly="1")
    time.sleep(18)
    sane(bench.sniffer.since(start, bench.identity("a")), 128, clock_class=13)
    return slave_measures(slave, 6, 50_000)


def test_better_master(bench: Bench) -> str:
    """A better ptp4l: never spoken over, taken over from, given back to."""
    other = bench.ptp4l("b", priority1="100")
    time.sleep(8)
    check(bool(bench.sniffer.since(0, bench.identity("b"), ANNOUNCE)), "ptp4l is no master")
    start = time.monotonic()
    daemon = bench.daemon("a")
    daemon.wait_for("passive", 5)
    time.sleep(10)
    check(not bench.sniffer.since(start, bench.identity("a")), "it sent while passive")
    master = daemon.status()["grandmaster"]
    check(master["identity"] == bench.identity("b") and not master["self"], f"{master}")

    other.stop()
    last = bench.sniffer.since(0, bench.identity("b"), ANNOUNCE)[-1].at
    daemon.wait_for("master", 5)
    time.sleep(3)
    taken = bench.sniffer.since(last, bench.identity("a"), ANNOUNCE)[0].at - last
    check(2.9 < taken < 3.6, f"took over after {taken:.2f} s")

    start = time.monotonic()
    bench.ptp4l("b", priority1="100")
    daemon.wait_for("passive", 15)
    given = time.monotonic()
    first = bench.sniffer.since(start, bench.identity("b"), ANNOUNCE)[0].at
    time.sleep(5)
    check(not bench.sniffer.since(given + 0.2, bench.identity("a")), "it did not stop")
    sane(bench.sniffer.since(last, bench.identity("a")), 128)
    return f"took over after {taken:.2f} s, gave way {given - first:.2f} s after its first Announce"


def test_worse_master(bench: Bench) -> str:
    """A worse ptp4l gives way to it."""
    other = bench.ptp4l("b", priority1="200")
    time.sleep(8)
    daemon = bench.daemon("a")
    daemon.wait_for("master", 5)
    time.sleep(12)
    since = time.monotonic() - 6
    check(not bench.sniffer.since(since, bench.identity("b"), ANNOUNCE), "ptp4l still announces")
    check(daemon.status()["role"] == "master", "it is not the master")
    return slave_measures(other, 4, 50_000)


def test_bad_network(bench: Bench) -> str:
    """Loss, delay, jitter and reordering, in both directions."""
    daemon = bench.daemon("a")
    slave = bench.ptp4l("b", slaveOnly="1")
    daemon.wait_for("master", 6)
    netem = ("delay", "2ms", "1ms", "distribution", "normal", "loss", "10%",
             "reorder", "25%", "duplicate", "2%")
    # In the ports of the bridge, on the way to each host. In the hosts it would
    # lose the time a message left too, and ptp4l stops for 16 s after that.
    for host in ("a", "b"):
        bench.hub("tc", "qdisc", "add", "dev", f"port-{host}", "root", "netem", *netem)
    start = time.monotonic()
    time.sleep(40)
    found = [o for o, _ in slave.measured()]
    status = daemon.status()
    check(status["role"] == "master", "it is not the master")
    check(status["messages"]["malformed"] == 0, f"{status['messages']}")
    check(len(found) >= 20, f"{len(found)} measurements")
    ours = bench.sniffer.since(start, bench.identity("a"))
    sane(ours, 128)
    contiguous(ours, SYNC)
    return f"{len(found)} measurements, {status['messages']['delayResp']} Delay_Req answered"


def test_link(bench: Bench) -> str:
    """The interface down, the cable out, and another address."""
    daemon = bench.daemon("a")
    slave = bench.ptp4l("b", slaveOnly="1")
    daemon.wait_for("master", 6)
    for change in ("interface", "cable"):
        def link(state: str, how: str = change) -> None:
            if how == "interface":
                bench.on("a", "ip", "link", "set", "eth0", state)
            else:
                bench.hub("ip", "link", "set", "port-a", state)
        link("down")
        daemon.wait_for("nolink", 1)
        check(not daemon.status()["link"], "link is true")
        time.sleep(4)
        if change == "cable":
            bench.on("a", "ip", "address", "del", "10.67.0.1/24", "dev", "eth0")
            bench.on("a", "ip", "address", "add", "10.67.0.9/24", "dev", "eth0")
        start = time.monotonic()
        link("up")
        daemon.wait_for("master", 6)
        before = len(slave.measured())
        time.sleep(10)
        ours = bench.sniffer.since(start, bench.identity("a"))
        check(bool(ours) and ours[0].at - start >= 2.9, "sent before it had listened")
        sane(ours, 128)
        check(len(slave.measured()) >= before + 4, f"the slave did not come back: {slave.log}")
    return "back after both"


def snooping_switch(bench: Bench) -> None:
    """Turns the bridge into a switch that sends a group to its members only.

    It does so once somebody asks who they are, and it is not the one who asks:
    that is a second bridge, in host c. It asks when it starts and then not for
    two minutes, as a real one does.
    """
    bench.on("c", "ip", "link", "add", "br1", "type", "bridge", "mcast_query_use_ifaddr", "1",
             "mcast_query_response_interval", "100", "mcast_startup_query_interval", "100")
    bench.on("c", "ip", "address", "flush", "dev", "eth0")
    bench.on("c", "ip", "address", "add", "10.67.0.3/24", "dev", "br1")
    bench.on("c", "ip", "link", "set", "eth0", "master", "br1")
    bench.hub("ip", "link", "set", "br0", "type", "bridge", "mcast_snooping", "1")
    bench.on("c", "ip", "link", "set", "br1", "up")
    bench.on("c", "ip", "link", "set", "br1", "type", "bridge", "mcast_querier", "1")
    time.sleep(4)


def members(bench: Bench) -> list[str]:
    """The ports of the bridge that have a member of the PTP group."""
    done = subprocess.run(inside("hub", "bridge", "-json", "mdb", "show"), check=True,
                          capture_output=True, timeout=10)
    return [entry["port"] for table in json.loads(done.stdout) for entry in table["mdb"]
            if entry["grp"] == "224.0.1.129"]


def pull_the_cable(bench: Bench) -> float:
    """Of host a, for two seconds. Returns when it was back."""
    bench.hub("ip", "link", "set", "port-a", "down")
    time.sleep(2)
    check("port-a" not in members(bench), "the bridge still knows a member without a cable")
    bench.hub("ip", "link", "set", "port-a", "up")
    return time.monotonic()


def delay_req(minor_version: int = 0) -> bytes:
    return bytes((DELAY_REQ, minor_version << 4 | 2, 0, 44)) + bytes(40)


def answers(daemon: Daemon) -> int:
    """How many of 50 Delay_Req that host b sends to the group are answered."""
    time.sleep(1.2)
    before = daemon.status()["messages"]["delayResp"]
    with namespace("b"), socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as slave:
        slave.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, b"eth0")
        for _ in range(50):
            slave.sendto(delay_req(), ("224.0.1.129", 319))
            time.sleep(0.05)
    time.sleep(1.2)
    return daemon.status()["messages"]["delayResp"] - before


def test_snooping(bench: Bench) -> str:
    """The cable out and in again, on a switch that forgets who was behind it."""
    snooping_switch(bench)
    daemon = bench.daemon("a")
    daemon.wait_for("master", 6)
    check("port-a" in members(bench), f"members: {members(bench)}")
    # Not ptp4l here: when its master is gone it leaves the group, the switch
    # asks who is left, and that would do the daemon's part.
    answered = [answers(daemon)]
    # The kernel says twice that it is in a group, up to ten seconds apart. The
    # second time must not come when the cable is back.
    time.sleep(6)
    pull_the_cable(bench)
    daemon.wait_for("nolink", 1)
    daemon.wait_for("master", 6)
    answered.append(answers(daemon))
    check(answered == [50, 50], f"{answered} of 50 answered before and after")

    bench.ptp4l("b", priority1="100")
    daemon.wait_for("passive", 15)
    back = pull_the_cable(bench)
    time.sleep(12)
    ours = bench.sniffer.since(back, bench.identity("a"))
    check(not ours, f"{len(ours)} messages with a better master there")
    check(daemon.status()["role"] == "passive", daemon.status()["role"])
    return f"{answered} of 50 Delay_Req answered, and nothing sent over a better master"


def test_no_stamps(bench: Bench) -> str:
    """The times its Syncs leave stop coming: the standby has to take over."""
    stops_after = 2  # seconds: ten Syncs, of --tx-timeout-ms each
    first_retry = 60  # kFirstRetryWait, from when it stopped
    latest = stops_after + first_retry + 3
    earliest = first_retry - 2
    main = bench.daemon("a")
    standby = bench.daemon("b", "--preset", "standby")
    main.wait_for("master", 6)
    standby.wait_for("passive", 6)
    time.sleep(3)
    # The Syncs are dropped before the interface, which is where they would get
    # their time. The Announces go on.
    bench.on("a", "tc", "qdisc", "add", "dev", "eth0", "clsact")
    bench.on("a", "tc", "filter", "add", "dev", "eth0", "egress", "protocol", "ip", "u32",
             "match", "ip", "dport", "319", "0xffff", "action", "drop")
    start = time.monotonic()
    standby.wait_for("master", 9)
    took = time.monotonic() - start
    main.wait_for("passive", 4)
    settled = time.monotonic()
    time.sleep(15)
    check(not bench.sniffer.since(settled + 0.2, bench.identity("a")), "it still sends")
    check(standby.status()["role"] == "master", "the standby does not")
    check(main.status()["syncsFailing"], "it does not say why it is passive")

    # They are back, and it finds out by itself.
    bench.on("a", "tc", "qdisc", "del", "dev", "eth0", "clsact")
    main.wait_for("master", latest - (time.monotonic() - start))
    back = time.monotonic() - start
    check(back > earliest,f"it tried again after {back:.1f} s")
    standby.wait_for("passive", 3)
    time.sleep(3)
    check(main.status()["role"] == "master", "it is not back")
    check(not main.status()["syncsFailing"], "it says they are still failing")
    return f"over in {took:.1f} s, and back after {back:.1f} s"


def test_standby(bench: Bench) -> str:
    """Two of these: the standby takes over and gives back."""
    main = bench.daemon("a")
    standby = bench.daemon("b", "--preset", "standby")
    # With its own 128 ptp4l takes itself for better than the standby's 200, and
    # follows nobody, slave only or not.
    slave = bench.ptp4l("c", slaveOnly="1", priority1="255")
    main.wait_for("master", 6)
    standby.wait_for("passive", 6)
    time.sleep(8)
    results = []
    for how in (signal.SIGTERM, signal.SIGKILL):
        main.process.send_signal(how)
        main.process.wait()
        last = bench.sniffer.since(0, bench.identity("a"), ANNOUNCE)[-1].at
        standby.wait_for("master", 5)
        time.sleep(6)
        first = bench.sniffer.since(last, bench.identity("b"), ANNOUNCE)[0].at
        check(first - last < 3.6, f"took over after {first - last:.2f} s")

        main = bench.daemon("a")
        main.wait_for("master", 5)
        back = time.monotonic()
        standby.wait_for("passive", 3)
        given = time.monotonic() - back
        time.sleep(5)
        check(not bench.sniffer.since(back + given + 0.2, bench.identity("b")), "it did not stop")
        results.append(f"{how.name}: over in {first - last:.2f} s, back in {given:.2f} s")
    sane(bench.sniffer.since(0, bench.identity("b")), 200)
    slave_measures(slave, 15, 50_000)
    return ", ".join(results)


def test_preset(bench: Bench) -> str:
    """The preset file and SIGHUP."""
    preset = bench.folder / "preset"
    preset.write_text("nonsense\n")
    daemon = bench.daemon("a", "--preset-file", str(preset))
    daemon.wait_for("master", 6)
    check(daemon.status()["preset"] == "default", "a wrong name was taken")
    rates = {"default": (-3, 0), "tight": (-4, 0), "conservative": (0, 1), "standby": (-3, 0)}
    begin = time.monotonic()
    for name, (sync, announce) in rates.items():
        preset.write_text(name)
        daemon.process.send_signal(signal.SIGHUP)
        time.sleep(0.5)
        start = time.monotonic()
        time.sleep(8)
        check(daemon.status()["preset"] == name, f"{daemon.status()['preset']}, not {name}")
        ours = bench.sniffer.since(start, bench.identity("a"))
        sane(ours, 200 if name == "standby" else 128, announce)
        syncs = [m for m in ours if m.type == SYNC]
        check(all(m.log_interval == sync for m in syncs), "logSyncInterval")
        check(abs(len(syncs) - 8 * 2**-sync) <= 2, f"{name}: {len(syncs)} Sync in 8 s")
    preset.write_text("wrong")
    daemon.process.send_signal(signal.SIGHUP)
    time.sleep(1.5)
    check(daemon.status()["preset"] == "standby", "a wrong name was taken")
    # Nobody writes to it: to wait for that is to stop sending.
    preset.unlink()
    os.mkfifo(preset)
    daemon.process.send_signal(signal.SIGHUP)
    time.sleep(1.5)
    check(daemon.status()["preset"] == "standby", "a file that is none was taken for a missing one")
    for kind in (SYNC, FOLLOW_UP, ANNOUNCE):
        contiguous(bench.sniffer.since(begin, bench.identity("a")), kind)
    check(daemon.stop() == 0, "exit code")
    check(daemon.status()["role"] == "stopped", "not stopped in the file")
    return "four of them, without a gap in the sequence"


def test_truncated(bench: Bench) -> str:
    """A request cut short by a driver, as the Compute Module 5's cuts PTP 2.1."""
    daemon = bench.daemon("a")
    daemon.wait_for("master", 6)
    udp = struct.pack("!HHHH", 319, 319, 8 + 44, 0)
    head = bytearray(struct.pack("!BBHHHBBH4s4s", 0x45, 0, 72, 1, 0, 1, 17, 0,
                                 socket.inet_aton("10.67.0.2"), socket.inet_aton("224.0.1.129")))
    total = sum(struct.unpack("!10H", head))
    struct.pack_into("!H", head, 10, ~(total % 65535) & 0xFFFF)
    whole = bytes.fromhex("01005e000181 020000000002 0800") + head + udp + delay_req(1)
    with raw_socket("b", "eth0") as raw:
        for _ in range(5):
            raw.send(whole[:42 + 34] + whole[42 + 42:])
    time.sleep(3)
    count = daemon.status()["messages"]["truncatedPackets"]
    check(count == 5, f"{count} counted")
    return "5 of 5 counted"


def test_clocks(bench: Bench) -> str:
    """TestPhcClock on two simulated PTP clocks (netdevsim)."""
    run("modprobe", "netdevsim", quiet=True)
    new = Path("/sys/bus/netdevsim/new_device")
    if not new.exists():
        raise Skipped("no netdevsim in this kernel")
    numbers = (6701, 6702)
    try:
        clocks = []
        names = []
        for number in numbers:
            before = set(os.listdir("/sys/class/ptp"))
            new.write_text(f"{number} 1")
            time.sleep(0.5)
            clocks.append(f"/dev/{(set(os.listdir('/sys/class/ptp')) - before).pop()}")
            names.append(os.listdir(f"/sys/bus/netdevsim/devices/netdevsim{number}/net")[0])
        ip("link", "set", names[0], "up")
        environment = {"PATH": os.environ["PATH"], "AES67_TEST_PHC": names[0],
                       "AES67_TEST_OTHER_PHC": clocks[1]}
        done = subprocess.run([str(bench.build / "TestPhcClock")], env=environment,
                              check=False, capture_output=True, text=True, timeout=60)
        check(done.returncode == 0, done.stdout + done.stderr)
        return done.stdout.splitlines()[-2].split("|", 1)[-1].strip()
    finally:
        for number in numbers:
            with contextlib.suppress(OSError):
                Path("/sys/bus/netdevsim/del_device").write_text(str(number))


def resident_kb(process: subprocess.Popen[bytes]) -> int:
    """Of the daemon itself: ip netns exec has turned into it."""
    text = Path(f"/proc/{process.pid}/status").read_text()
    return int(text.split("VmRSS:")[1].split()[0])


def test_soak(bench: Bench, seconds: int) -> str:
    """A long run: no memory growth, no leak, not one wrong or missing message."""
    main = bench.daemon("a")
    standby = bench.daemon("b", "--preset", "standby")
    slave = bench.ptp4l("c", slaveOnly="1")
    main.wait_for("master", 6)
    standby.wait_for("passive", 6)
    time.sleep(60)
    start = time.monotonic()
    daemons = (main, standby)
    memory = [resident_kb(d.process) for d in daemons]
    files = [len(os.listdir(f"/proc/{d.process.pid}/fd")) for d in daemons]
    time.sleep(seconds)
    grown = [resident_kb(d.process) - m for d, m in zip(daemons, memory, strict=True)]
    check(max(grown) <= 128, f"grew by {grown} kB")
    now = [len(os.listdir(f"/proc/{d.process.pid}/fd")) for d in daemons]
    check(now == files, f"files open: {files} and then {now}")
    ours = bench.sniffer.since(start, bench.identity("a"))
    sane(ours, 128)
    for kind in (SYNC, FOLLOW_UP, ANNOUNCE):
        contiguous(ours, kind)
    announces = [m for m in ours if m.type == ANNOUNCE]
    syncs = [m for m in ours if m.type == SYNC]
    gap = max(after.at - before.at for before, after in itertools.pairwise(announces))
    counted = f"{len(announces)} Announce ({gap:.2f} s apart at most), {len(syncs)} Sync"
    check(abs(len(announces) - seconds) <= 3, f"{counted} in {seconds} s")
    # A virtual machine that is not given the processor for more than 125 ms
    # loses a Sync, and that is no fault of the daemon.
    check(7.6 * seconds <= len(syncs) <= 8 * seconds + 12, f"{counted} in {seconds} s")
    check(not bench.sniffer.since(start, bench.identity("b"), ANNOUNCE), "the standby announced")
    return (f"{counted}, memory {memory} kB grew {grown}, "
            + slave_measures(slave, seconds // 2, 50_000))


@contextlib.contextmanager
def network(build: Path) -> Iterator[Bench]:
    remove()
    # In memory, where the daemon's status file belongs: writing it waits for the
    # disk, and the messages wait with it.
    folder = Path(tempfile.mkdtemp(prefix=PREFIX, dir="/run"))
    try:
        bench = Bench(build, folder)
        try:
            yield bench
        finally:
            bench.close()
    finally:
        remove()


def remove() -> None:
    for host in (*HOSTS, "hub"):
        if Path(f"/run/netns/{PREFIX}{host}").exists():
            ip("netns", "del", PREFIX + host, quiet=True)


TESTS: dict[str, Callable[[Bench], str]] = {
    "start": test_start, "slave": test_slave, "locked-class": test_locked_class,
    "better": test_better_master, "worse": test_worse_master,
    "bad-network": test_bad_network, "link": test_link, "snooping": test_snooping,
    "no-stamps": test_no_stamps, "standby": test_standby,
    "preset": test_preset, "truncated": test_truncated, "clocks": test_clocks,
}


def passes(name: str, test: Callable[[Bench], str], build: Path, may_skip: bool) -> bool:
    try:
        with network(build) as bench:
            try:
                print(f"ok    {name}: {test(bench)}", flush=True)
            except Skipped:
                raise
            except Exception:
                # Where nobody can go and look, as in CI, the ends of them have to do.
                print(f"      {name}: logs in {bench.folder}", flush=True)
                for log in sorted(bench.folder.glob("*.log")):
                    end = log.read_text(errors="replace").splitlines()[-8:]
                    print(f"      {log.name}", *end, sep="\n        ", flush=True)
                raise
    except Skipped as why:
        print(f"{'skip' if may_skip else 'FAIL'}  {name}: skipped, {why}", flush=True)
        return may_skip
    except Failure as failure:
        print(f"FAIL  {name}: {failure}", flush=True)
        return False
    # One that breaks is one that failed, and the others still run.
    except Exception:  # noqa: BLE001
        print(f"FAIL  {name}:\n{traceback.format_exc()}", flush=True)
        return False
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description="The daemon against real programs.")
    parser.add_argument("build", type=Path)
    parser.add_argument("--soak", type=int, default=0, metavar="SECONDS")
    parser.add_argument("--only", choices=[*TESTS, "soak"])
    parser.add_argument("--no-skips", action="store_true", help="a test that is skipped has failed")
    options = parser.parse_args()
    tests = dict(TESTS)
    if options.soak:
        tests["soak"] = lambda bench: test_soak(bench, options.soak)
    if options.only:
        if options.only not in tests:
            parser.error("--only soak wants --soak SECONDS")
        tests = {options.only: tests[options.only]}
    if os.geteuid() != 0:
        print("this wants root", file=sys.stderr)
        return 2

    build = options.build.resolve()
    failed = 0
    for name, test in tests.items():
        failed += not passes(name, test, build, may_skip=not options.no_skips)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
