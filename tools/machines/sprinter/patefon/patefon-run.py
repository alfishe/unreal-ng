#!/usr/bin/env python3
"""Run the Patefon player on a Sprinter with a chosen sound card and record what it did.

Needs a running emulator with the WebAPI and a DSS hard disk whose SYSTEM.BAT starts
Patefon with a playlist. For every card and ISA slot it starts the first track, then
presses "next" through the playlist and stores, per step, a digest of the screen, of
the card's audio and of the ISA journal. Two runs of the same build must give the same
digests; a run after a change to the sound cards must give the digests of the run before it.

  patefon-run.py --disk patefon-hdd.img --out result.json [--card neogs] [--slot 1]
"""
import argparse
import base64
import hashlib
import json
import os
import sys
import urllib.request

# card[@ram]: the classic GS also in its stock 128 K, where Patefon refuses the larger modules
CLASSIC = ["neogs", "gs", "gs@2m", "gs-lw"]
# Patefon's "Next track" button: mouse steps from the top left corner of its screen
NEXT_BUTTON = (101, 80)


class Api:
    def __init__(self, base):
        self.base = base.rstrip("/") + "/api/v1/emulator"

    def call(self, method, path, body=None):
        data = None if body is None else json.dumps(body).encode()
        request = urllib.request.Request(self.base + path, data=data, method=method,
                                         headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(request, timeout=600) as answer:
            return json.loads(answer.read() or b"{}")

    def get(self, path):
        return self.call("GET", path)

    def post(self, path, body=None):
        return self.call("POST", path, body if body is not None else {})


def create_body(spec, slot):
    card, _, ram = spec.partition("@")
    body = {"model": "SPRINTER", "sprinter": {"bios": "3.06"}}
    if card == "ultrags":   # an ISA card of its own, not a ZX-bus card
        body["sprinter"].update({"isa_slot1": "ultrags"} if slot == 1 else {"isa_slot1": "none", "isa_slot2": "ultrags"})
        return body
    if card == "neogs" and slot == 1 and not ram:
        return body  # the shipped configuration
    name = f"isa.{slot}"
    body["slots"] = {name: card, name + ".adapter": "sprinter-isa-zxbus", name + ".fit": "unrealistic"}
    if ram:
        body["slots"][name + ".ram"] = ram
    if slot == 2:
        body["sprinter"].update({"isa_slot1": "none", "isa_slot2": "zxbus"})
    return body


def digest(data):
    return hashlib.sha256(data).hexdigest()[:16]


def run_one(api, disk, card, slot, steps):
    source = "ug" if card == "ultrags" else "gs"
    emu = api.post("/start", create_body(card, slot))["id"]
    at = "/" + emu

    def frames(count):
        api.post(at + "/run_frames", {"frames": count})

    try:
        api.post(at + "/pause")
        api.post(at + "/media/ide0.master/insert", {"path": disk, "access": "session"})
        api.post(at + "/reset")
        api.post(at + "/pause")
        frames(900)
        result = {"card": card, "slot": slot, "isa": api.get(at + "/state/isa")["summary"], "steps": []}
        api.post(at + "/keyboard/tap", {"key": "enter", "frames": 3})
        for step in range(steps):
            if step:
                api.post(at + "/mouse/glide", {"dx": -1000, "dy": 1000})
                api.post(at + "/mouse/glide", {"dx": NEXT_BUTTON[0], "dy": -NEXT_BUTTON[1]})
                frames(100)
                api.post(at + "/mouse/click", {"button": "left", "frames": 5})
            frames(2400)
            api.post(at + "/audio/capture", {"action": "start", "seconds": 3, "source": source})
            frames(170)
            audio = api.get(at + "/audio/capture/result?wav=true")
            with open(audio["wav_path"], "rb") as wav:
                sound = wav.read()
            os.remove(audio["wav_path"])
            screen = base64.b64decode(api.get(at + "/capture/screen?format=png")["data"])
            journal = api.get(at + "/state/isa/journal?last=512")["entries"]
            result["steps"].append({
                "step": step + 1,
                "left_rms": round(audio["left"]["rms"], 6),
                "right_rms": round(audio["right"]["rms"], 6),
                "audio": digest(sound),
                "screen": digest(screen),
                "journal": digest(json.dumps(journal, sort_keys=True).encode()),
                "png": base64.b64encode(screen).decode(),
            })
        return result
    finally:
        api.call("DELETE", at)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", default="http://localhost:8090")
    parser.add_argument("--disk", required=True, help="DSS hard disk image with Patefon")
    parser.add_argument("--out", required=True, help="result JSON; screenshots go beside it")
    parser.add_argument("--card", action="append", help="default: " + ", ".join(CLASSIC))
    parser.add_argument("--slot", action="append", type=int, choices=[1, 2])
    parser.add_argument("--steps", type=int, default=4, help="playlist entries to try")
    args = parser.parse_args()

    api = Api(args.base)
    results = []
    out_dir = os.path.dirname(os.path.abspath(args.out))
    os.makedirs(out_dir, exist_ok=True)
    stem = os.path.splitext(os.path.basename(args.out))[0]
    for card in args.card or CLASSIC:
        for slot in args.slot or [1, 2]:
            run = run_one(api, os.path.abspath(args.disk), card, slot, args.steps)
            for step in run["steps"]:
                with open(os.path.join(out_dir, f"{stem}-{card}-{slot}-{step['step']}.png"), "wb") as png:
                    png.write(base64.b64decode(step.pop("png")))
                print(card, slot, step, flush=True)
            print(card, slot, run["isa"], flush=True)
            results.append(run)
    with open(args.out, "w") as out:
        json.dump(results, out, indent=1, sort_keys=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
