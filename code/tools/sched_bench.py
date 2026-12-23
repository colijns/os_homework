#!/usr/bin/env python3
"""Run a Lab6 workload on WSL/Linux and summarize scheduler trace logs."""

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import selectors
import shutil
from statistics import mean
import subprocess
import tempfile
import time

LOADS = {"equal": 0, "mixed": 1, "weighted": 2}
TICK_MS = 10
DONE = re.compile(rb"^SCHED_BENCH done (\w+) (\d+)\n", re.MULTILINE)
JOB = re.compile(rb"^SCHED_BENCH job (\d+) (\d+) (\d+) (\d+)$", re.MULTILINE)


@dataclass
class Job:
    work: int
    priority: int
    burst_hint: int
    arrival: int | None = None
    ready_at: int | None = None
    first_run: int | None = None
    running_at: int | None = None
    finish: int | None = None
    wait: int = 0
    cpu: int = 0
    dispatches: int = 0

    def ready(self, tick):
        if self.ready_at is not None or self.running_at is not None or self.finish is not None:
            raise ValueError("a worker became ready from an invalid state")
        if self.arrival is None:
            self.arrival = tick
        self.ready_at = tick

    def start(self, tick):
        if self.ready_at is None or tick < self.ready_at:
            raise ValueError("a worker was dispatched without a ready event")
        if self.first_run is None:
            self.first_run = tick
        self.wait += tick - self.ready_at
        self.ready_at = None
        self.running_at = tick
        self.dispatches += 1

    def stop(self, tick, state):
        if self.running_at is None or tick < self.running_at:
            raise ValueError("a worker stopped without a matching dispatch")
        self.cpu += tick - self.running_at
        self.running_at = None
        if state == b"ready":
            self.ready(tick)
        elif state == b"exit":
            self.finish = tick


def clean_serial(data):
    return data.replace(b"\r", b"").replace(b"100 ticks\n", b"")


def read_report(path):
    data = clean_serial(path.read_bytes())
    end = DONE.search(data)
    scheduler = re.search(rb"^sched class: (\S+)$", data, re.MULTILINE)
    if end is None or scheduler is None:
        raise ValueError(f"{path}: missing scheduler name or benchmark completion marker")

    jobs = {
        int(pid): Job(int(work), int(priority), int(burst))
        for pid, work, priority, burst in JOB.findall(data)
    }
    if len(jobs) != int(end[2]) or not jobs:
        raise ValueError(f"{path}: incomplete worker list")

    switches = 0
    arrival_seen = False
    remaining = len(jobs)
    for line in data[:end.start()].splitlines():
        if line.startswith(b"SCHED_TRACE ready "):
            _, _, tick, pid = line.split()
            if int(pid) in jobs:
                jobs[int(pid)].ready(int(tick))
                arrival_seen = True
        elif line.startswith(b"SCHED_TRACE switch "):
            _, _, tick, previous, following, state = line.split()
            tick, previous, following = int(tick), int(previous), int(following)
            if previous == following or state not in (b"ready", b"blocked", b"exit"):
                raise ValueError(f"{path}: invalid context-switch event")
            if arrival_seen and remaining:
                switches += 1
            if previous in jobs:
                jobs[previous].stop(tick, state)
                remaining -= state == b"exit"
            if following in jobs:
                jobs[following].start(tick)

    if remaining:
        raise ValueError(f"{path}: trace is missing a worker's exit")

    print(f"{path} | {scheduler[1].decode()} | {end[1].decode()}")
    print("pid,iterations,priority,burst_hint_ticks,wait_ms,response_ms,"
          "turnaround_ms,cpu_ms,dispatches")
    responses, turnarounds = [], []
    for pid, job in jobs.items():
        response = (job.first_run - job.arrival) * TICK_MS
        turnaround = (job.finish - job.arrival) * TICK_MS
        responses.append(response)
        turnarounds.append(turnaround)
        print(f"{pid},{job.work},{job.priority},{job.burst_hint},{job.wait * TICK_MS},"
              f"{response},{turnaround},{job.cpu * TICK_MS},{job.dispatches}")
    print(f"mean wait {mean(job.wait * TICK_MS for job in jobs.values()):.1f} ms | "
          f"mean response {mean(responses):.1f} ms | mean turnaround {mean(turnarounds):.1f} ms | "
          f"{switches} context switches in worker window")


def capture_qemu(build, log_path, timeout):
    qemu = os.environ.get("QEMU", "qemu-system-riscv64")
    command = [qemu, "-machine", "virt", "-smp", "1", "-nographic", "-bios", "default",
               "-device", "loader,file=bin/ucore.img,addr=0x80200000"]
    with log_path.open("wb") as log, subprocess.Popen(
        command, cwd=build, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
    ) as guest:
        try:
            deadline = time.monotonic() + timeout
            tail = b""
            with selectors.DefaultSelector() as selector:
                selector.register(guest.stdout, selectors.EVENT_READ)
                while selector.select(max(0, deadline - time.monotonic())):
                    chunk = os.read(guest.stdout.fileno(), 65536)
                    if not chunk:
                        break
                    log.write(chunk)
                    data = clean_serial(tail + chunk)
                    if DONE.search(data):
                        return
                    tail = (tail + chunk)[-256:]
                    if time.monotonic() >= deadline:
                        break
        finally:
            guest.terminate()
            try:
                guest.wait(timeout=2)
            except subprocess.TimeoutExpired:
                guest.kill()
                guest.wait()
    raise ValueError(f"{log_path}: guest did not finish the workload within {timeout:g} seconds")


def run_bench(args):
    if re.fullmatch(r"[a-zA-Z_]\w*", args.policy, re.ASCII) is None:
        raise ValueError("--policy must be a C scheduler-class symbol")
    if args.timeout <= 0:
        raise ValueError("--timeout must be positive")
    source = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="lab6-sched-bench-") as temp:
        build = Path(temp)
        for directory in ("kern", "libs", "tools", "user"):
            shutil.copytree(source / directory, build / directory)
        shutil.copy2(source / "Makefile", build / "Makefile")
        env = os.environ.copy()
        env["DEFS"] = " ".join(filter(None, (
            env.get("DEFS"), f"-DSCHED_POLICY={args.policy}", "-DSCHED_BENCH_TRACE",
            f"-DSCHED_BENCH_LOAD={LOADS[args.workload]}",
        )))
        subprocess.run(["make", "-j4", "build-sched_bench"], cwd=build, env=env, check=True)
        capture_qemu(build, args.log, args.timeout)
    read_report(args.log)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)

    run = modes.add_parser("run", help="build a clean copy and boot the selected workload")
    run.add_argument("--policy", default="default_sched_class")
    run.add_argument("--workload", choices=LOADS, default="mixed")
    run.add_argument("--log", type=Path, required=True)
    run.add_argument("--timeout", type=float, default=30)

    report = modes.add_parser("report", help="summarize one or more saved serial logs")
    report.add_argument("logs", type=Path, nargs="+")
    args = parser.parse_args()

    try:
        if args.mode == "run":
            run_bench(args)
        else:
            for path in args.logs:
                read_report(path)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
