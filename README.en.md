# Home Server Toolbox

[简体中文](README.md) · **English** · [繁體中文](README.zh-TW.md)
<!-- This file mirrors README.md section by section (README.zh-TW.md too). When you
     change one, change all three: headings and code blocks must line up, and inside
     code blocks translate only the comments — never the commands. -->

A Qt6 desktop tool for Linux, for driving the various jobs a home server has to do.

![Main window: navigation on the left, system status gauges (the motherboard board shows CPU / memory / NVMe / SATA / GPU live)](doc/img/screenshot.png)

<img src="doc/img/claude-banned.svg" width="72" alt="Claude avatar crossed out"> **Claude and I are sworn enemies**

> The UI is a dark machine-room console style; colour tokens and implementation notes are in
> [doc/THEME.md](doc/THEME.md). There are also 4 styled HTML mock-ups in [doc/demos/](doc/demos/).

## Features

- **📊 Status dashboard** — system resource monitoring (CPU, memory, disks, network)
- **🎬 Scenes** — start / stop chosen services and VMs per time window
  - Add, edit and delete scenes; each has a start time, an end time and repeat weekdays
  - Different scenes can each control several system / user services, plus VMs from the VM manager
  - Timed execution needs the toolbox to stay running; settings live in `~/.config/ServerToolbox/scenes.toml`
- **💾 Storage** — block device tree, partition mounting, S.M.A.R.T health checks
  - **Readiness detection** — compares `/etc/fstab` against what is actually mounted and reports each partition as ready / not ready / not configured
  - **Live mount state** — read/write or read-only, who the mount belongs to (owner and group of the mount
    point), the directory permission bits and used / total capacity sit right in the device tree columns;
    the data comes from the `/proc/mounts` option list, the mount point directory itself and `statvfs`.
    Double-click or right-click "Mount details…" for the whole picture: UUID, label, the `/etc/fstab`
    entry, and the places where the options fstab asks for disagree with the ones actually in effect
    (that line is what explains "why did this volume go read-only")
  - **Context menu** — mount to… / unmount / open in file manager / mount details / copy device path and
    mount point. The mount dialog can mount read-only and, for filesystems that carry no Unix ownership
    (NTFS, exFAT, FAT), takes `uid=`, `gid=` and `umask=` so you decide who owns the mount
  - **Change owner** — hand the volume to a different user. Which route is taken is decided by the
    **filesystem type**, not by the user: NTFS / exFAT / FAT / FUSE carry no Unix ownership, so their owner
    is invented at mount time from `uid=` / `gid=` and can only be changed by unmounting and remounting with
    new options (the change lives in the mount options only, fstab wins after a reboot); ext4 / XFS / btrfs
    store ownership inside the filesystem and refuse `uid=`, so those go through `chown` and the change is
    persistent. The dialog shows the exact commands it is about to run, and if the unmount succeeds but the
    remount fails, the volume is put back with the original options
  - **Full page** — the "Mount management" block that used to be embedded below is gone and the device
    tree now fills the page; that df table still lives under the "File mounts" navigation entry
  - **Hidden loop devices** — ISO, Snap and AppImage loop mounts are filtered out by default (a checkbox shows them); refreshing tries to keep the currently selected real device selected
- **🖥️ VM manager** — one place for QEMU/KVM and VirtualBox guests
  - Visual editing of guest config (CPU, memory, disks, network, port forwarding, …)
  - One disk list: the system disk (boot disk, virtio/SATA/IDE selectable) and data disks in the same list, with qemu-img / VBoxManage disk creation
  - Hardware passthrough (PCI devices, hugepages)
  - One "Network" group: QEMU (user/bridge/tap + NIC model + VNC), VirtualBox (NAT/bridged + NIC model + bridge NIC)
  - VirtualBox only: guest OS (including 64-bit presets), UEFI/BIOS firmware, ACPI/IOAPIC, RDP remote control (VRDE)
  - VirtualBox NAT port forwarding (written into `--natpf1`; old rules are deleted and rebuilt on restart)
  - Autostart
  - **Wait for mount point** — mounts not-yet-ready fstab devices before booting a guest, which fixes disks that mount late after boot
  - One-click start / stop, VNC connect
- **🎮 Media options** — volume and resolution control [experimental]
- **🤖 AI options** — AI chat
- **⚙️ Services** — manage system services
- **🌐 Service portal** — scans the ports this machine is listening on and turns them into cards (no `ss`/`netstat`/`lsof` needed — this image has none of them)
  - **Port → card** — each card shows the name, port, process and bind addresses, and an address you can open. Names and purposes come from **process identification rules**: a rule looks at `/proc/<pid>/comm` and the command line (`sshd` / `smbd` / `jellyfin` / `websockify` / `qemu-system` …); an unrecognized port falls back to the process name, then to "port N". Standard and upstream default ports (22 / 445 / 8096 …) are used only as a last resort, when the owning process is invisible (running as non-root)
  - **Copy / Open** — copy the address, or hand it to the local browser. When the image has no browser (and no `xdg-open`), **Open** says so and how to fix it instead of doing nothing
  - **Every card has its own "edit"** — rename, add a note, change the address, hide it; action cards can be deleted too. A separate **"add card"** button adds either a hand-written port card (a stopped service, an external link) or an **action card**: IPMI power (on / off / cycle / locate LED, through the local bmc-ctl), IPMI fans (auto / low / medium / high plus a custom minimum speed), IPMI power profile (ThermalProfile: default / max performance / min power), host shutdown or host reboot (`systemctl poweroff/reboot`). Action buttons ask for confirmation again, and on the web version they also require the current user's password (the same check as the DSH unlock). **IPMI cards are gated by detection**: the toolbox probes for bmc-ctl plus passwordless permission and disables those three types (saying what is missing) when the machine has no IPMI; the model name comes from DMI, so only Dell machines say "iDRAC (model)" and everything else says IPMI/BMC — this is public software and must not assume the user runs a server. Stored in `~/.config/ServerToolbox/portal.toml` (inside the container that is the host's `c00-app/config`)
  - **QEMU VM cards (power them on and off)** — detection order: first the toolbox's own VM
    manager (`vms.toml`; the boot command is rebuilt live with `buildQemuArgs`, so config edits
    carry over), then a scan of QEMU processes (`qemu-system-*` / `qemu-kvm`) — so VMs started
    by scripts rather than by the toolbox are recognized too. Name, RAM, vCPUs, VNC port,
    forwarded ports, monitor/QMP sockets and the system disk are parsed from the command line;
    `websockify` command lines reveal "web port → VNC port", which gives the card an "open
    console" button without hardcoding some machine's 6090. The card carries **power on /
    graceful shutdown / force stop** buttons (confirmed first; on the web version the current
    user's password is also required): power on re-runs the command line (or the `args` saved
    in `portal.toml`) detached via `setsid` and waits up to 6 s to confirm the process is
    really there; graceful shutdown sends `system_powerdown` to the monitor/QMP socket (like
    pressing the chassis power button — the guest shuts itself down); force stop sends
    `SIGTERM`, then `SIGKILL` after 5 s. When a script-started VM is first seen, its whole
    command line is recorded in `portal.toml` (the `args` of its `kind="vm"` entry), so the
    card survives the VM stopping and can boot it again as-is. **VMs created in the VM manager
    keep their card for good** (it follows `vms.toml`): after shutdown the card stays visible
    with a "power on" button, and the portal does not offer delete/hide for it (remove the VM
    itself on the VM manager page). Only script-started VMs follow the portal's own record:
    deleting a running one hides it, deleting a stopped one really removes it. When the app
    runs in a container (the c00 desktop), the host root is at `/host`:
    paths resolve through it and the host's QEMU is launched via the host's own `ld.so` +
    library paths (container and host glibc differ); the host PID namespace is shared
    (`--pid=host`), so `kill()` works directly, and the socket directory (e.g.
    `/run/ServerToolbox`) is created before booting so QEMU does not fail to bind
  - **Every card has its own "delete"** — a manual or action card is removed from `portal.toml`; for a scanned
    port card (something really listening) delete means **hide**: it stops being shown, and the service itself
    is never touched (the toolbox is read-only). Hidden cards show up as "hidden: N (restore)" under the
    service grid — one click brings them all back.
  - **Resource cards** — CPU (interval usage from two `/proc/stat` samples), memory (`MemAvailable`), the fullest disk volume (one entry per block device)
  - **Port lookup table** — **built from the scan**: only the ports this machine is actually listening on, and every row's name and purpose is derived from the process. Rows for services that are not running are not in the table (use "add card" to keep a card for them). Machine-specific detail is appended to the rows: the IPMI row appears only when IPMI is detected, Dell says "iDRAC (model)" and everything else says "in-band IPMI (IPMI/BMC)"; a running QEMU guest annotates the row its web / VNC / forwarded port belongs to (those ports come from scanning this machine — "which guest uses 6090" is one machine's private convention and is never hardcoded).
    **Right-click any row to create a card straight from it**: a single-port row becomes one card; a row covering several ports (one process listening on several, say Samba's 445 / 139) lists them so you can pick one or "create all". The row's name and note are carried into the card, which is created as a manual card and stays after the service stops. A port that already has a card is not duplicated — the menu offers "edit card".
    Out-of-band BMC links are not local ports — they belong to one machine's config, so they live as a card in `portal.toml`, not in this table.
  - **Web version (8088)** — the same data layer in a browser, styled and behaving like the old nginx
    portal: dark gradient background, an accent stripe on top of each card, breathing status dots, and a
    grip in the top-right corner for **drag-to-reorder** (saved on drop, plus a "restore default order"
    button). The performance cards (CPU / memory / disk) live in the **same grid** as the service cards,
    so a performance card can be dragged below a service card too. The toolbox serves HTTP itself, default `http://<host IP>:8088`, with no nginx and no static
    files; the page polls `/api/state` every 10 s. The order is POSTed to `/api/order` and stored in
    `portal.toml` under `order`, so every browser and device sees the same order (the old version could
    only keep it in local storage). If 8088 is taken (say the old nginx portal is still running) it does
    not pretend to start: the desktop page says why and retries every 5 s, and the "stop the nginx
    portal" button stops and removes the host pod `portal`. The port lives under `[web]` in
    `~/.config/ServerToolbox/portal.toml`.
    The page title is configurable too: `[web] title = "Home services"` replaces both the browser tab
    and the big heading (defaults to 服务门户); a page refresh is enough, no restart.
    "Web services only" is **on by default**, and the web version follows it (unchecking it makes both
    surfaces list more cards) — it keeps known HTTP ports plus manual cards, so SSH / raw VNC ports do not
    become cards.
  - **DSH token: unlock with a password (desktop page and web version)** — the DSH URL carries
    `…/?token=…` and the token changes on every start. The card first shows a masked token (first 4 +
    last 4); "解锁 token" asks for the **current user's login password** (default `cody`, change via
    `[gate] user`). After a successful check the card shows the full token and "打开" appends
    `?token=…` (the copy button copies that URL too). The password is verified against the host's
    `/etc/shadow` (always the current password; falls back to the portal's `.dshpasswd` when it is not
    readable), and the token is read from DSH's own log (last `token=`) or the portal's `dsh.token`.
    Password and token only live in memory; on the web page the unlock lasts for the current page only,
    and five wrong attempts get a one-minute 429.
  - **Advertised address (multiple NICs)** — the "对外地址" control on the page is an **editable
    combo box** listing every local IPv4 (plus "自动"); pick one or type it. The auto choice is not
    necessarily the NIC you reach the box through — this machine has `wlp4s0 10.0.1.221` (WiFi) and
    `tun0 10.126.126.2` (tunnel) and auto picks the former. Once set, card addresses, the web URL and
    `/api/state`'s `host` all follow it; it is stored as `[web] host`.
- **📋 Logs** — application logs plus system log viewing
- **📂 File mounting** — mount management for disk devices
- **📁 NAS** — pick partitions and drag lines between them: mdadm builds a RAID exported as iSCSI, mergerfs merges several partitions into one directory, or the mirror keeps two copies and exports via SMB
  - The parameters sit on three tabs (left to right = the order you work in): **RAID striped
    volume** (name, stripe granularity, write policy, the two mirror copies, the merged
    directory — everything about how the disks are put together), **File sharing service**
    (iSCSI / SMB — how the volume is handed out) and **Extension services**. Array settings no
    longer pile up above the tabs, and the "RAID mount directory" radio that could not be clicked
    is gone.
  - **Install the dependency components** — the full-width orange banner at the very top of the
    page. It knows `dnf` / `apt-get` / `pacman`: first a confirmation dialog (what is missing →
    which packages get installed, which commands get run, and an honest "cannot install this" for
    what the package manager cannot provide), then the sudo password, then the package manager's
    output streams into the log pane on the page as it runs. If it fails you get its own words
    back — no pretending it worked.
  - Once everything is installed, the button and the "Missing: …" line at the top right disappear
    together; if something goes missing again, any refresh brings them back
  - `configfs` not mounted, no LIO modules in the kernel, the nasrs engine absent — these are **not
    something a package can fix**, so they are deliberately not in the "Missing: …" line
    (otherwise you get the contradictory "the button is gone but it still says something is
    missing"). They are written at the bottom of the export tab instead, with the ready-made
    commands to fix them, and only mentioned for the iSCSI export path
  - Package names follow each distribution's naming (Debian/Ubuntu use `targetcli-fb` and
    `samba-common-bin`; Arch's official repositories have no targetcli at all, so no AUR package is
    slipped in to make the UI look complete)
  - **mergerfs merged directory (third-party FUSE)** — pick ≥2 partitions: the sources are their
    **existing mount points**, and mergerfs unions them into one directory under `/mnt/<name>`.
    No backing file, no touching the partitions, no wiping — plain user permissions are enough.
    Usable capacity = **the sum of free space on each partition**.
    - **It is not RAID0** and the UI does not call it RAID0: a file lands entirely on one partition,
      there is no striping; a disk dies, the files on that partition die — not the whole volume.
      That sentence sits in the box permanently, not in a tooltip.
    - The only parameter you choose is the **write policy** (which partition a new file goes to):
      most free space (mfs, default, evens out usage), end of list (eol, easy to account for but the
      first partition takes every write), least free space (lfs). Picking one prints its consequence
      in the status bar right away. The old "stripe granularity" row is hidden for mergerfs.
    - The top **install button picks its route by what the system can do**: on apt systems the
      distro has a package, so it runs `apt-get install`; openEuler / Fedora repos do not
      (verified: `dnf list --available mergerfs` answers `No matching Packages`) and Arch only has
      it in AUR — there it **compiles from source**: fetch `mergerfs_*.orig.tar.gz` from the Debian
      pool, `make -j`, `strip`, install to `/usr/local/bin/mergerfs`. That works because mergerfs
      vendors libfuse (the author's fork, built into `libfuse.a` and linked statically), so **no
      distro fuse3 development headers are needed** — the very thing that is missing on openEuler.
      g++ (C++17), make and curl are enough. About 1.2 MB, with a `--version` self-check afterwards.
      (The same script also exists standalone: `packaging/build-mergerfs.sh`.)
    - A failed build never looks like success: the confirmation dialog lists every command first,
      the package manager's / compiler's own words go into the log pane, and a `--version` that
      does not run counts as failure.
    - The only exit is SMB (it gives a directory, there is no block device to export as iSCSI).
      Mounting the merged directory is mergerfs's own action: the "mount merged directory" button
      lives on the **RAID striped volume** tab next to the parameters, not as an export radio.
  - **Software mirror RAID1 (`nasrs mirror`)** — pick exactly two partitions: both end up holding a
    complete copy of the directory, and visitors read one of them. It is the only one of the three
    engines that works **end to end today** — no root, no kernel modules, no NBD/LIO, and the sync
    itself does not even go through pkexec
    - Usable capacity is **one copy**, not the sum of the two. When both copies sit on the same
      physical disk, red text states the consequence (that disk dies, both copies die = zero
      redundancy) and a **“Got it”** button sits on the right: clicking it lets sync and the
      check run, **and the whole red line folds away** (the “the copies still die together”
      sentence moves to the status bar; changing the pair of partitions brings the line back). **It does not hard-block** — using it as a backup directory on the same disk is a
      legitimate thing to want (it guards against accidental deletion, not against disk failure),
      and the UI should not decide for the user that they do not want a copy. The acknowledgement
      is keyed to **this pair of partitions**: change the pair and you have to acknowledge again
      (with a boolean, one unrelated acknowledgement would permanently clear the rule that most
      needs blocking). The 5-minute auto-sync goes through the same gate. A member count that is
      not 2 **gets no** “Got it” button: who is primary and which copy takes over after a failure
      are undefined there, so one click cannot make the semantics clear.
    - Sync **only adds, never deletes**: something you delete by mistake on the primary does not
      follow it over. Clearing extra files off the copy needs its own checkbox and, like array
      creation, typing the volume name to confirm
    - The only export path is SMB (what it hands out is a directory, not a block device). You can
      choose whether visitors read the primary or the secondary; while reading the secondary the
      share is **forced read-only** — writes by visitors would be silently overwritten by the next
      sync, which is worse than never allowing them
  - **The root and /boot partitions are not offered as bays** — partitions carrying `/`,
    `/boot` or `/boot/efi` (including the real partition underneath an LVM volume or an
    encrypted container) are not listed at all: a root partition in mergerfs would pull the
    system directories into the merged volume, and wiping `/boot` makes the machine
    unbootable. When the app runs in a container the check reads the host's mount table
    (`/host/proc/1/mounts`) — the inner container only sees its own overlay root, so
    without this the rule would silently do nothing.
  - **Colour lines under the bays** — a partition that already belongs to an array or a
    merged volume gets a line under its bay; same colour = same volume, hovering names
    the volume, and a matching legend sits right below the panel. Each route is detected
    by its own evidence: mdadm reads `/proc/mdstat`; mergerfs is recovered from its own
    process argv (the mount table keeps only the basename of each source — verified:
    `/vol1:/vol2` shows up as `vol1:vol2` in `/proc/mounts`, the paths survive only in
    argv); the mirror route looks for `<mountpoint>/<volume>.nas-mirror` itself (nasrs
    keeps no state file). It only draws, it never blocks: a mirror and a merged volume may
    legitimately share partitions, so selectability stays with `Nas::judge`. But once the
    line is there, nobody has to guess that a partition is still empty.

## Running inside a container (Podman / Docker)

At startup the program checks whether it is running in a container, and if it is, shows a
warning dialog: *some features cannot work properly in a container*. It has to be a **dialog**
rather than a line of text on some page — failing inside a container looks like everything
working: the disks, processes and ports it reads are the container's, not the host's, and
nothing complains. The real example is in this repo's history: inside a container
`/proc/mounts` has an overlay as its root, the host's `/` and `/boot` are not in the table at
all, and the NAS page offered the partition carrying the root filesystem as an array member.

- **Why it claims "container"** (the dialog's *show the evidence* button lists them, it does
  not just assert): `/run/.containerenv` (left by Podman), `/.dockerenv` (left by Docker), the
  `container=` environment variable, and whether **our own `/`** is an overlay layer from
  container storage. The last one deliberately looks only at the root line: the host's own
  `/proc/self/mountinfo` contains overlay lines of the containers it runs (4 on this machine),
  so searching the whole table for "containers/storage" would warn people running the program
  directly on the host that they are "in a container".
- **The dialog names what specifically is untrustworthy on this machine**, from live checks
  rather than a canned list: host root not mounted at `/host` → the disk and mount pages list
  the container's devices; no shared PID namespace with the host → VM management, the service
  portal and the status page show the container's processes and ports; `/dev/kvm` cannot be
  opened → VMs cannot start; no systemd in the container → the service page has nothing to
  manage. Sharing the PID namespace cannot be established by reading the host's
  `/proc/1/ns/pid` (a magic symlink; reading another process's needs ptrace access, and even
  `--privileged` gets `Permission denied` here), so it falls back to checking whether our own
  ns inode is the initial PID namespace's `4026531836`. That can only err conservative
  (reporting "not shared" when the host is itself a container), never the other way.
- **`--daemon` (headless) writes it to stderr**, as does `QT_QPA_PLATFORM=offscreen` (the
  headless self-check) — a modal dialog there would just park the main loop in a box nobody
  can see
- **It pops every time and offers no "don't show again"**: this program's normal deployment *is*
  a rootful Podman desktop container, so a remembered dismissal would silence the only place
  that says out loud what stays true on every start

## Dependencies

- Qt6 (Core, Widgets)
- An emoji font (for the UI icons; most distributions do not ship one, and the icons render as `□` — see "Emoji font")
- toml++ (a C++17 TOML parser, vendored)
- QEMU (at runtime, needed by the VM manager)
- `systemd` (needed by service management)

## Build

```bash
# Install dependencies (Arch Linux / Manjaro)
sudo pacman -S qt6-base cmake gcc

# Build
mkdir build && cd build
cmake ..
make -j$(nproc)

# Run
./server-toolbox
```

## Configuration file

VM definitions live in `~/.config/ServerToolbox/vms.toml`, in TOML format.

## Running headless (`--daemon`)

The portal web version can run on its own: no window, no `DISPLAY`, just the HTTP server.

```bash
server-toolbox --daemon --config /etc/servertoolbox/portal.toml
```

- Same behaviour as inside the GUI (same `PortalData` / `PortalWebServer`): cards, drag order,
  action buttons, password checks and the DSH token all work — there is just no window, so cards
  are edited in the TOML file.
- `--config <file>` picks the portal config (accepted by `--daemon` and by the GUI too). Without
  it the default `~/.config/ServerToolbox/portal.toml` is used (inside the container, the host's
  `c00-app/config`).
- A busy port is not fatal: the log names the reason (`The bound address is already in use`) and
  it retries every 5 seconds, taking over as soon as the other process stops.
- `SIGTERM` / `SIGINT` shut it down cleanly, so systemd can own it:

```ini
# /etc/systemd/system/server-toolbox-portal.service
[Unit]
Description=Home Server Toolbox portal (web only)
After=network-online.target

[Service]
ExecStart=/usr/local/bin/server-toolbox --daemon --config /etc/servertoolbox/portal.toml
Restart=on-failure
# Pick the user you need: the action password check reads the host's /etc/shadow and falls
# back to ~/portal/secrets/.dshpasswd; IPMI actions also need the sudoers entry.
User=root

[Install]
WantedBy=multi-user.target
```

`--help` lists every flag (including the internal `--health-daemon` and `--reboot`).

## Watchdog auto-reboot

The tool ships a `servertoolbox-watchdog` system service (root, started at boot). It probes the
nginx port periodically; as soon as nginx refuses connections it validates SSH with a **protocol
handshake**. When **nginx refuses connections and SSH cannot complete its handshake** (connection
refused, hangs without answering, or times out — i.e. userspace is broken while the kernel is
still alive), it reboots the machine.

- SSH health is decided by receiving the `SSH-...` protocol banner, not by TCP reachability alone:
  a wedged sshd or a hung system can still complete the three-way handshake on behalf of a
  listening socket, so checking the port alone misses the case.
- Before acting it checks the **reboot cooldown** (`cooldown_sec`) so it cannot reboot in a loop.
- Rebooting **degrades in layers**: `systemctl reboot` first (a clean reboot); if the system is
  still unresponsive after 15 seconds, it goes through the kernel's **Magic SysRq**
  (`sync → umount → reboot`), bypassing all of userspace.
- On the "Status" page, **🛡 Install watchdog** configures and installs the service. The install
  dialog has a **also configure kernel-level hang detection** checkbox that reuses the same sudo
  password; you can also set a **weekly rest window** (a scheduled graceful reboot, see below), and
  there are **🔄 Test hard reboot** and **♻️ Disable kernel detection** actions.

### Kernel-level hang detection

Installing the watchdog can enable kernel-level hang detection at the same time (written to
`/etc/sysctl.d/95-servertoolbox-hang.conf`, removable at any time via "♻️ Disable kernel detection"):

- `softlockup_panic` / `hardlockup_panic` / `panic_on_oops`: a stuck CPU (hard lockups use the NMI,
  so they are caught even with interrupts off) or a kernel oops triggers a panic, and
  `kernel.panic = 10` reboots 10 seconds later.
- `kdump`: on a crash, the crash kernel captures a vmcore and the kernel log into `/var/crash/`
  (the `crashkernel` memory reservation is already in the boot parameters).
- `hung_task_panic` (off by default): also reboot when a task stays in D state for more than 120s;
  this catches disk/IO wedges best, but legitimate large I/O can trigger a false reboot, so enable
  it if you need it.

> Note: kernel-level detection relies on the kernel's own detection threads still running. If the
> machine freezes completely (even NMI cannot get in), you still need a hardware watchdog or an
> external power cycle.

### Weekly rest window (scheduled graceful reboot)

The install dialog has a **weekly rest window (scheduled graceful reboot)** checkbox: pick the
weekdays to rest (Monday…Sunday, multiple allowed) and one time window (`HH:mm → HH:mm`), and the
watchdog reboots the machine on **the first check after the window opens** — meant for letting the
machine "take a break" in the quiet hours.

- It reboots gracefully (`systemctl reboot`), falling back to the kernel-level Magic SysRq hard
  reboot if nothing happened within 15 seconds.
- Each rest day triggers at most once: the executed date is written to `rest_last_run` in the
  config, and the daemon starts again at boot, so it cannot loop-reboot inside the same window.
- A start time later than the end time means a **window crossing midnight** (e.g. 22:00 → 02:00,
  attributed to the start day).
- Settings live in `~/.config/ServerToolbox/health.toml`: `rest_enabled`, `rest_days`
  (ISO weekday, 1 = Monday … 7 = Sunday), `rest_start`, `rest_end`, `rest_last_run`.

### Forced reboot from the command line

`server-toolbox` accepts `--force-reboot`, which performs the kernel-level hard reboot described
above directly (requires root):

```bash
sudo server-toolbox --force-reboot
```

> Note: `--force-reboot` reboots by writing to `/proc/sys/kernel/sysrq`, so it only works while the
> kernel can still respond; run without root it fails on permissions and does nothing.

## Installing locally

`build-install.sh` installs system dependencies, builds, and installs the program into
`~/.local/bin`:

```bash
./build-install.sh
# or (the first time, when it installs dependencies)
sudo ./build-install.sh
```

Run it afterwards as `~/.local/bin/server-toolbox`. If that path is not in your `PATH`, run
`export PATH="$HOME/.local/bin:$PATH"`.

## Emoji font

The 📊💾🖥️📂⚙️ icons in the UI are Unicode emoji, rendered by a font. **Most distributions do not
ship an emoji font** (Ubuntu server has none at all — `fc-list | grep -ci emoji` returns 0), so the
icons render as `□`.

Installing a font is usually not enough — you also need fontconfig's emoji generic-name rewrite
rules, which come from the package's maintainer scripts. If you only unpack the font files
(`dpkg-deb -x`) without running the install scripts, the rules are missing, and the symptom is that
`fc-list` lists the font and `fc-match emoji` looks fine, yet matching by character still fails to
find an emoji font.

```bash
sudo apt install fonts-noto-color-emoji    # Debian/Ubuntu
sudo pacman -S noto-fonts-emoji            # Arch
# Without sudo: put the font in ~/.local/share/fonts/, then add a fontconfig rule
mkdir -p ~/.config/fontconfig/fonts
cat > ~/.config/fontconfig/fonts/99-emoji-fallback.conf <<'EOF'
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig>
  <match target="pattern">
    <test qual="any" name="family"><string>emoji</string></test>
    <edit name="family" mode="assign" binding="same"><string>Noto Color Emoji</string></edit>
  </match>
</fontconfig>
EOF
fc-cache -f
```

Verify with Qt's own criterion, not with `fc-match <character>` — that command line does no charset
matching, so it only proves the font is not indexed; it says nothing about whether rendering will
be missing glyphs:

```cpp
QFontMetricsF fm(QFont());        // coverage under the real fallback chain
fm.inFontUcs4(0x1F4CA);           // true = it can actually draw it
```

`U+FE0F` (the variation selector) is always false under `inFontUcs4`, which is normal — it is not
supposed to have a glyph. In practice Qt does not draw it as a box either, so keeping spellings like
`⚠️` and `▶️` with the FE0F in the code is safe.

The AppImage bundles this font and is not affected by this section.

### LIO / iSCSI gotchas (verified on this machine)

Exporting a block device needs **`target_core_iblock`** (= IBLOCK = `/backstores/block`), not
`target_core_file` just because the name looks closer — the latter is FILEIO, which corresponds to
`/backstores/fileio`, and loading it does not make a `block` directory appear under `/backstores/`
at all.

| Module | modinfo description | Backstore |
|---|---|---|
| `target_core_iblock` | TCM IBLOCK subsystem plugin | `block` (block device) |
| `target_core_file` | TCM FILEIO subsystem plugin | `fileio` (plain file) |
| `target_core_user` | TCM USER subsystem plugin | `user` (userspace, depends on uio) |

Persistence: on Ubuntu `targetcli saveconfig` writes to
**`/etc/rtslib-fb-target/saveconfig.json`**, not the `/etc/target/saveconfig.json` found in older
documentation. The boot restore unit `target.service` (`targetctl restore`) comes from
**python3-rtslib-fb**; `targetcli-fb` only installs `targetclid.service/socket` — installing just
the targetcli gives you no automatic restore.

The in-house RAID0 route (`nasrs serve` + `raid.rs` + `nbd.rs`) has been deleted wholesale and
that slot now uses third-party **mergerfs**. The reason for deleting it is exactly this paragraph:
exporting as a block device needs loop/NBD + root + kernel modules, and the cheaper road does not
exist — `tcmu`, `libtcmu` and `tcmu-rs` do not exist on crates.io, GitHub has only two experimental
repositories untouched for years, and writing raw uio + netlink yourself is a multi-week job.
`serve` computed the layout and exited with code 3, never end to end, so that box honestly said
"engine not implemented" for as long as it existed. mergerfs is finished, packaged and in
distribution repositories; the price is that it hands you a directory, not a block device, so the
box claims neither striping nor redundancy, and capacity is the sum of free space.

The mirror route is a different thing and goes `nasrs mirror`: a purely user-space **one-way**
copy — write to a temporary file, `sync_all`, then `rename`, with mtimes preserved via
`utimensat`, so the second round only copies what actually changed. Any difference is resolved in
favour of the primary and **never by comparing timestamps** (clocks are not trustworthy). It
touches neither FUSE, nor NBD, nor LIO, so none of the export-layer problems above are on its
path. nasrs now does exactly this one thing. The
mirror is usable day to day.

## Packaging an AppImage

The font ships in the package (about 27 MB). `EMOJI_FONT=none` drops it (saves 9.5 MB), and
`EMOJI_FONT=/path/to.ttf` picks a different font.

One command produces a single-file executable (no install; copy it to another x86_64 Linux and run
it directly):

```bash
./packaging/build-appimage.sh
# → dist/server-toolbox-1.1.0-x86_64.AppImage
VERSION=1.2.0 ./packaging/build-appimage.sh     # custom version
```

Scope: machines **with X / GL** (desktops), not headless servers. libGL, libEGL and X11 are left to
the host, as AppImage practice dictates, so on a server with no GL (this host, openEuler 26.09, is
one) the AppImage stops at `libEGL.so.1: cannot open shared object file`. To run on such a machine,
use the container image (`Containerfile`, which ships mesa and libglvnd).

What gets packaged: the program itself + `llama-proxy` + **`nasrs` (the in-house mirror engine)**
+ **Qt's own libraries and plugins** (core/gui/widgets/network/dbus, the xcb / wayland platform
plugins, imageformats), plus **`libproxy`** (a direct dependency of QtGui, 14 KB, and server
distributions often do not install it). **mergerfs has two sources, both found via**
next to the program → `../lib` → `/usr/local/bin` → `/usr/bin` → `PATH`: apt systems install the
distro package; on dnf/pacman the one-click install compiles it from source
(`packaging/build-mergerfs.sh`, statically linked vendored libfuse, no distro fuse3 headers) and
leaves it in `/usr/local/bin` (or copies it next to the program). It is not shipped inside the
AppImage — building it needs g++/make, and the FUSE helper and kernel fuse module belong to the
system anyway. libc, libGL, X11, ICU and other system libraries are never
included — the normal AppImage practice is to rely on the host's system libraries, and bundling
glibc instead tends to crash on other distributions.

The self-check does three things, none of which is "it runs on the build machine":
1. AppDir structure (AppRun / desktop / icon / Qt libs / platform plugins / emoji font / nasrs);
2. **dependency closure**: treat the bundled `usr/lib` as the only library path and see who is still
   `not found` (whitelisted system libraries are filtered out, so anything left is a real hole);
3. AppRun must put the bundled `usr/lib` into `LD_LIBRARY_PATH` — without that line the package
   starts fine on a machine that has Qt (using the system Qt, the bundled copy unused) and blows up
   on a machine that does not.

A missing `nasrs` **stops the build**: losing the mirror engine means shipping a crippled package
— it starts fine, the UI only says "the nasrs engine is not next to the program" when you pick the
in-house engine, and a startup self-check cannot catch that. To really build a package without the
in-house engine, set `ALLOW_MISSING_NASRS=1`. Emoji font and license lookup handle both Debian and
RPM layouts (`/usr/share/fonts/truetype/noto/` vs `/usr/share/fonts/google-noto-emoji/`,
`/usr/share/licenses/…`), so a package built on openEuler ships the font too.

You need appimagetool once before the first run:

```bash
curl -L -o build/appimagetool \
  https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
chmod +x build/appimagetool
```

To run the AppImage or appimagetool in an environment **without FUSE** (containers, CI), add
`export APPIMAGE_EXTRACT_AND_RUN=1` to bypass mounting.

## The header screenshot

The image at the top is `doc/img/screenshot.png` (a static file in the repo). The headless
screenshot scaffolding — `app_shot`, `board_shot` and every UI probe under `preview/` — has been
**removed**, so there is no one-command way to regenerate that image after a UI change: verify UI
changes on a real desktop. To replace the image, take a desktop screenshot and overwrite
`doc/img/screenshot.png`.

Before taking a screenshot, make sure an emoji font is available, otherwise every icon will be a
`□` — see the section above.

## License

MIT + NO CLAUDE License (MITNC-1.0) — see the [LICENSE](LICENSE) file. On top of the MIT grant, it explicitly excludes Anthropic/Claude-related parties (Claude models and products, crawlers, training pipelines), prohibiting them from using, training on, or data-mining this Work in any form.
