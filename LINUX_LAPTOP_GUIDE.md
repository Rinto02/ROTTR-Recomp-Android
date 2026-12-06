# Running the boot test on a Linux laptop (MX Linux, 4 GB RAM, HDD)

This builds one small program, `rottr_host_boot`, that runs the same PE loader, x86-64
executor and Win32 layer as the phone app, on your laptop. It prints the exact failing
instruction, module+RVA, last API calls and registers. Iterating here is much faster
than building an APK and copying logs from the phone.

**What it can and cannot do (honest limits)**
- It runs the CPU/loader/Win32 startup only. No graphics, no audio, no movies, no menu.
- Guest file access to the game folder is not mapped yet. The runner only uses the folder
  to find ROTTR.exe and the DLLs. If the game fails on opening a data file, that is a
  known gap, not a bug in your files.
- It cannot prove the game boots. It only shows how far startup gets and why it stops.
- Never upload or commit your game files. Only paste the program's text output.

## 1. Prepare (one time)
```bash
sudo apt update
sudo apt install -y git cmake g++ make python3 ninja-build
```
Low RAM: add 4 GB swap so the compiler is not killed.
```bash
sudo fallocate -l 4G /swapfile && sudo chmod 600 /swapfile
sudo mkswap /swapfile && sudo swapon /swapfile
```
Check: `free -m` should show swap 4095.

## 2. Get the code and build only the runner
```bash
git clone https://github.com/Rinto02/ROTTR-Recomp-Android.git
cd ROTTR-Recomp-Android
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DROTTR_BUILD_DXVK=OFF \
      -DCMAKE_CXX_FLAGS="-O1"
cmake --build build --target rottr_host_boot -j1
```
`-j1` keeps memory low. On an HDD expect roughly 10 to 30 minutes the first time.
Later updates: `git pull` then the same build line (only changed files rebuild).
If the build is killed ("Killed", "cc1plus"), the swap is missing; redo section 1.

## 3. Run it
Point it at the folder that holds ROTTR.exe (your extracted Steam folder):
```bash
ulimit -v unlimited
./build/rottr_host_boot "/path/to/ROTTR-game" --max-instructions 50000000 2>&1 | tee boot.txt
```
It reserves about 16 GiB of virtual address space. That is address space, not RAM, so
4 GB is fine. If you see "could not reserve guest memory", run
`sudo sysctl vm.overcommit_memory=1` and retry.

Output ends with `BOOT_FAIL` / `STOP` lines, the RIP as `module!rva`, the recent guest
RIPs and the last API calls.

## 4. Send the result
Send `boot.txt` (it contains no game data). Include the last 60 lines at minimum.
With it I can fix the failing instruction or Win32 call, push, and you re-run
`git pull` + the build line + step 3. Repeat until it stops failing.

## Troubleshooting
| Symptom | Fix |
|---|---|
| `cmake: command not found` | install step in section 1 |
| compiler "Killed" | enable swap, keep `-j1` |
| "could not reserve guest memory" | `ulimit -v unlimited`, `vm.overcommit_memory=1` |
| "ROTTR.exe not found" | pass the folder that directly contains it; name is case-insensitive |
