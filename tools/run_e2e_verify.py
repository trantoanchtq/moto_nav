#!/usr/bin/env python3
"""
End-to-end verification:
1. Build hcmc_demo.mnav
2. Start sim_pc.exe --headless --port 9021 --record vietnam_ride.mnavtrace
3. Run phone_sim.py --scenario vietnam_full against 127.0.0.1:9021
4. Verify ACKs, off-route, reroute, trace recording, and PNG screenshots
5. Run sim_pc.exe --headless --replay vietnam_ride.mnavtrace to verify deterministic replay
"""

import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import build_tiles
import phone_sim


def main() -> int:
    sim_exe = ROOT / "build" / "sim_pc.exe"
    if not sim_exe.exists():
        print(f"Missing {sim_exe}", file=sys.stderr)
        return 1

    out_dir = ROOT / "tests" / "out"
    frames_dir = out_dir / "frames_e2e"
    replay_dir = out_dir / "frames_replay"
    shutil.rmtree(frames_dir, ignore_errors=True)
    shutil.rmtree(replay_dir, ignore_errors=True)
    frames_dir.mkdir(parents=True, exist_ok=True)
    replay_dir.mkdir(parents=True, exist_ok=True)

    mnav_path = out_dir / "hcmc_demo.mnav"
    signs_path = out_dir / "signs_city.bin"
    ways = build_tiles.generate_demo_hcmc_ways()
    tiles = build_tiles.clip_and_encode_tiles(ways)
    build_tiles.write_mnav(mnav_path, tiles)
    sz, sa = build_tiles.generate_demo_signs()
    build_tiles.write_signs_bin(signs_path, sz, sa)

    trace_path = out_dir / "vietnam_ride.mnavtrace"
    if trace_path.exists():
        trace_path.unlink()

    sim_proc = subprocess.Popen(
        [
            str(sim_exe),
            "--headless",
            "--exit-on-disconnect",
            "--port", "9021",
            "--record", str(trace_path),
            "--screenshot-dir", str(frames_dir),
            "--max-seconds", "30",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    try:
        time.sleep(0.4)
        res = phone_sim.run_phone_sim("127.0.0.1", 9021, mnav_path, "vietnam_full", pace_s=0.08)
        print("phone_sim result:", res)
        assert res["acks_err"] == 0, f"ACK errors: {res}"
        assert res["acks_ok"] >= 5, f"Too few ACKs: {res}"
        assert res["tiles_sent"] >= 1, "No tiles sent"
        assert res["off_route_events"] >= 1, "Off-route not detected"
        assert res["reroutes"] >= 1, "Reroute not triggered"
        assert res["sign_updates"] >= 2, f"Too few traffic sign updates: {res}"
        sim_out, _ = sim_proc.communicate(timeout=15)
        print("sim_pc live output:\n" + sim_out.strip())
        assert sim_proc.returncode == 0
        assert "rx_err=0" in sim_out
        assert "dropped=0" in sim_out
    finally:
        if sim_proc.poll() is None:
            sim_proc.kill()

    assert trace_path.exists() and trace_path.stat().st_size > 200
    pngs = sorted(frames_dir.glob("*.png"))
    print(f"Live E2E screenshots generated ({len(pngs)}): {[p.name for p in pngs]}")
    assert len(pngs) >= 3

    # Replay trace deterministically
    rep = subprocess.run(
        [
            str(sim_exe),
            "--headless",
            "--replay", str(trace_path),
            "--screenshot-dir", str(replay_dir),
        ],
        capture_output=True,
        text=True,
        timeout=25,
    )
    print("sim_pc replay output:\n" + rep.stdout.strip())
    assert rep.returncode == 0
    assert "rx_err=0" in rep.stdout
    rep_pngs = sorted(replay_dir.glob("*.png"))
    assert len(rep_pngs) >= 2
    print("E2E phone_sim -> sim_pc + record/replay: ALL PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
