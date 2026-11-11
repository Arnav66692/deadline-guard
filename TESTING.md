# Testing Deadline Guard on your own Raspberry Pi

> DRAFT for Arnav to put in his own words before sending.

Thanks for helping. Deadline Guard has only run in an emulator so far, and an emulator can't say anything real about timing. Your board can. You run one script, it tests the guard against every kind of AI failure, and you send me one file.

**Time:** about an hour of setup, then 2 to 3 hours where the board runs on its own.

## Two rules, please

1. **Don't post the results anywhere public.** That includes Discord channels, GitHub and social media. The QNX license says nobody can publish performance or test results of QNX without BlackBerry's written OK. Send them to me in a DM, and I keep them private too.
2. **Run it once and send whatever you get, pass or fail.** Please don't change the code, and don't rerun it to get a better score. A failure is a real result and I want it. If something broke during setup, that's different. Tell me and we'll sort it out.

## What you need

- A Raspberry Pi 4 or Pi 5 with 8 GB of RAM, with a heatsink or fan if you have one, and its proper power supply
- A **spare** microSD card of 32 GB or more. Flashing QNX wipes the card, so don't use the one with your Linux install on it
- A computer that can run QNX SDP 8.0. That means x86_64 Linux, or Windows or a Mac with Docker running an x86_64 Linux container
- Both on the same network
- A free QNX Everywhere account, in your own name

## 1. Get QNX

1. Sign up for QNX Everywhere and get the free non-commercial license. It has to be your own account, since the license is per person.
2. Install **QNX SDP 8.0** with the QNX Software Center. On Linux it goes to `~/qnx800` by default. On a Mac, QNX publishes a Docker setup for this at gitlab.com/qnx/projects/docker-mac. On Windows I haven't tried it, so message me first.
3. Flash **QNX 8.0 for Raspberry Pi** from the QNX Everywhere downloads onto the spare card, following QNX's guide for your Pi model.
4. Boot the Pi and find its IP address.

## 2. Let your computer log in to the Pi as root

The guard needs root on the board, for its real-time priority and its `/dev` entry. You need an ssh key:

```bash
ls ~/.ssh/id_ed25519.pub || ssh-keygen -t ed25519
```

Then add the contents of `~/.ssh/id_ed25519.pub` to `/root/.ssh/authorized_keys` on the Pi, and check it works:

```bash
ssh root@<pi-address> 'uname -a; id'
```

You should see `QNX` and `uid=0(root)`. If your image only lets you log in as a normal user, stop and message me before going further.

## 3. Get the code

I'll invite you to the GitHub repo. Then:

```bash
git clone <repo-url> deadline-guard
cd deadline-guard
git checkout <commit-I-send-you>
```

Run the script from wherever `qnxsdp-env.sh` is installed. That's your Linux machine, or inside the Docker container that has the SDP, as long as the container has `git`, `ssh`, `python3` and `tar`.

## 4. Do a 5 minute check first

```bash
scripts/p2-tester.sh --name <nickname> --smoke <pi-address>
```

Use a nickname with only letters, digits, `-` and `_`. The script builds the programs for the Pi, checks the board, copies everything over, runs a tiny version of every test and scores it. A smoke check isn't a result, so a MISS here is fine. What matters is that it reaches step 7 without `STOPPED:`. If it stops, send me the last 20 lines.

## 5. The real run

Reboot the Pi first, so it starts clean. Then:

```bash
scripts/p2-tester.sh --name <nickname> <pi-address>
```

Leave the Pi alone until it finishes. Don't log in to it, don't run anything else on it, and don't let it overheat or lose power. Your computer has to stay awake, so turn off sleep for the run. If your computer does sleep, the test keeps going on the Pi, but message me and I'll tell you how to fetch it.

## 6. Send it back

The script prints the path of one `.tar.gz` file at the end. DM me that file plus a few lines:

- Pi model and RAM
- Cooling: none, heatsink or fan
- Power supply: official or other
- Anything odd you noticed, like warnings, the Pi getting hot, or a restart

That's it. Thank you.

## If something goes wrong

| You see | Try |
|---|---|
| `the code has local changes` | `git stash`, then run again |
| `no QNX SDP found` | Run the script where `qnxsdp-env.sh` is, or set `QNX_SDP_ENV=/path/to/qnxsdp-env.sh` |
| `can't ssh to root@...` | Check step 2. If your key isn't `~/.ssh/id_ed25519`, set `TARGET_KEY=/path/to/key` |
| `the board isn't running QNX` | The address points at something else, maybe a Pi still booting Linux |
| `no slm on this image` | That's OK, the script skips that one test and says so |
| Stuck for more than 4 hours | Leave it. The script gives up by itself at 6 hours and tells you where the results are |
