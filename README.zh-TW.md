# 家用伺服器工具箱

[简体中文](README.md) · [English](README.en.md) · **繁體中文**
<!-- 本檔案與 README.md / README.en.md 逐節對應。改了這一份請同步另兩份：
     標題結構與程式碼區塊必須一一對齊，程式碼區塊裡只翻註解、命令本體一個位元組都不動。 -->

一個基於 Qt6 的 Linux 桌面工具，用來管理家用伺服器的各種功能。

![主介面：左側導覽 + 系統狀態儀表（主機板畫布即時顯示 CPU / 記憶體 / NVMe / SATA / GPU）](doc/img/screenshot.png)

<img src="doc/img/claude-banned.svg" width="72" alt="Claude 已劃除"> **我與 Claude 不共戴天**

> 介面採深色機房控制台風格；配色權杖與實作說明見 [doc/THEME.md](doc/THEME.md)；
> 另有 4 組風格化 HTML 設計稿在 [doc/demos/](doc/demos/)。

## 功能

- **📊 狀態儀表** — 系統資源監控（CPU、記憶體、磁碟、網路）
- **🎬 情境設定** — 依時間區段自動啟動 / 停止指定的服務與虛擬機
  - 情境可新增、修改、刪除，每個情境可設定開始 / 結束時間與重複的星期
  - 不同情境可分別控制多個系統 / 使用者服務，以及虛擬機管理裡的虛擬機
  - 排程執行需要讓工具箱持續開著，設定存在 `~/.config/ServerToolbox/scenes.toml`
- **💾 儲存管理** — 區塊裝置樹狀檢視、分割區掛載、S.M.A.R.T 健康檢查
  - **就緒狀態偵測** — 自動比對 `/etc/fstab` 與實際掛載點，顯示分割區「就緒 / 未就緒 / 未設定」狀態
  - **掛載實況** — 讀寫（rw / ro）、掛給誰（掛載點的擁有者與群組）、目錄權限位、已用 / 容量
    直接排在裝置樹的欄位裡，資料取自 `/proc/mounts` 的掛載選項、掛載點目錄本身與 `statvfs`。
    雙擊或右鍵「掛載詳情」看完整一份：UUID、卷標、fstab 條目，以及 fstab 期望的選項與
    實際生效的選項對不上的地方（「怎麼變唯讀了」就靠這一行）
  - **右鍵功能表** — 掛載到… / 卸載 / 在檔案管理器中開啟 / 掛載詳情 / 複製裝置路徑與掛載點。
    掛載對話方塊可勾選唯讀；NTFS、exFAT、FAT 這類檔案系統本身沒有 Unix 擁有者，
    可以直接填 `uid=` `gid=` `umask=` 決定掛給誰
  - **改擁有者** — 換這塊碟掛給哪個使用者，走哪條路由**檔案系統型別**決定，不是能選的：
    NTFS / exFAT / FAT / FUSE 這類沒有 Unix 擁有者的，擁有者是掛載時按 `uid=` `gid=` 現編的，
    只能卸載後帶新選項重掛（改動只在掛載選項裡，重開機後按 fstab 走）；
    ext4 / XFS / btrfs 的擁有者寫在檔案系統裡，`mount` 不認 `uid=`，走 `chown`，落盤持久。
    對話方塊即時列出即將執行的命令，卸載成功但掛載失敗會用原選項把碟掛回去
  - **獨佔整頁** — 下方原先嵌著的那塊「掛載管理」已經移除，裝置樹佔滿整頁；
    那份 df 表仍在導覽列的「檔案掛載」裡
  - **隱藏 loop 裝置** — 預設過濾 ISO、Snap、AppImage 等 loop 映像掛載項目，可勾選顯示；重新整理時盡量保留目前選取的一般裝置
- **🖥️ 虛擬機管理** — QEMU/KVM 與 VirtualBox 虛擬機的一站式管理
  - 可視化編輯虛擬機設定（CPU、記憶體、磁碟、網路、連接埠轉發等）
  - 統一的磁碟清單：系統碟（開機碟，可選 virtio/SATA/IDE 介面）與資料碟在同一個清單管理，支援 qemu-img / VBoxManage 建碟
  - 硬體直通（PCI 裝置、Hugepages）
  - 「網路設定」統一成一組：QEMU（user/bridge/tap + 網路卡型號 + VNC）、VirtualBox（NAT/橋接 + 網路卡型號 + 橋接網路卡）
  - VirtualBox 專屬：目標 OS（含 64-bit 預設值）、UEFI/BIOS 韌體、ACPI/IOAPIC、RDP 遠端控制（VRDE）
  - VirtualBox NAT 連接埠轉發（寫入 `--natpf1`，重複啟動時先刪除舊規則再重建）
  - 開機自動啟動
  - **等待掛載點** — 啟動前主動掛載 fstab 中尚未就緒的裝置，解決硬碟開機時延遲掛載的問題
  - 一鍵啟動 / 停止，VNC 連線
- **🎮 娛樂選項** — 音量與解析度控制 [實驗性]
- **🤖 AI 選項** — AI 對話
- **⚙️ 服務控制** — 管理系統服務
- **🌐 服務入口** — 把本機正在監聽的連接埠掃成卡片（不依賴 `ss`/`netstat`/`lsof` —— 這台的映像裡三個都沒有）
  - **連接埠 → 卡片** — 每張卡給出名字、連接埠、行程與綁定位址、可直接開啟的位址。名字與用途是**行程識別規則**
    現認的：規則看 `/proc/<pid>/comm` 與命令列（`sshd` / `smbd` / `jellyfin` / `websockify` / `qemu-system`…），
    認不出來的用行程名，再沒有就寫「連接埠 N」；只有歸屬行程看不見時（非 root 跑）才依標準口與上游預設口
    （22 / 445 / 8096…）兜底
  - **「複製」與「開啟」** — 複製位址，或交給本機瀏覽器開啟。映像裡沒有瀏覽器（也沒有 `xdg-open`）時，
    「開啟」會把這件事和安裝方式直接說出來，不會點了沒反應
  - **每張卡片自帶「編輯」** — 改名、加說明、改位址、隱藏；動作卡片還能直接刪掉。
    工具列另有一個 **「新增卡片」**：可以加一張手寫連接埠卡片（服務停了、外部連結），
    也可以加**動作卡片** —— IPMI 電源管理（開機 / 關機 / 重啟 / 定位燈，走本機
    bmc-ctl）、主機關機、主機重啟（`systemctl poweroff/reboot`）。動作卡片的按鈕
    按下去還要再確認一次；網頁版上這些動作要求再輸入目前使用者密碼（和 DSH 解鎖同一套驗證）。
    **IPMI 卡片先看機器有沒有 IPMI**：探測本機 bmc-ctl + 免密權限，沒有就把這三個類型
    在「新增卡片」裡停用並說明缺什麼；機型名也從 DMI 讀（Dell 才顯示 iDRAC（型號），
    別處只寫 IPMI/BMC）—— 這份程式是公開的，不能假設對方是伺服器。
    設定存在 `~/.config/ServerToolbox/portal.toml`（容器裡就是宿主上的 `c00-app/config`）
  - **QEMU 虛擬機卡片（可開關機）** — 認虛擬機的順序是：先認**工具箱自己的虛擬機管理員**
    （虛擬機管理頁那套 `vms.toml`，開機命令用 `buildQemuArgs` 現拼，改了設定跟著變），
    再**掃 QEMU 程序**（`qemu-system-*` / `qemu-kvm`）—— 於是那些不是工具箱建的、腳本起的
    虛擬機也能被認出來。名稱、記憶體、vCPU、VNC 連接埠、連接埠轉發、monitor / QMP socket、
    系統盤都從命令列讀；`websockify` 的命令列裡寫著「網頁連接埠 → VNC 連接埠」，用它給卡片配
    一個「開啟主控台」，不把某台機器上的 6090 寫死進程式。卡片上有 **開機 / 優雅關機 /
    強制停止** 三個按鈕（執行前確認，網頁版還要輸入密碼）：開機 = 按命令列（或 `portal.toml`
    裡記的 `args`）用 `setsid` 脫離工作階段跑起來、等 6 秒確認程序真的在；優雅關機 = 往
    monitor/QMP socket 發 `system_powerdown`（等於按機殼電源鍵，客戶機自己關）；強制停止 =
    先 `SIGTERM`、5 秒不走再 `SIGKILL`。腳本起的虛擬機第一次掃到時會把整條命令列記進
    `portal.toml`（`kind="vm"` 那條的 `args`），它停了以後卡片還在、還能照原樣開機。
    **虛擬機管理裡建的虛擬機，卡片跟著 `vms.toml` 走、一直都在**：關機以後也不隱藏，
    卡片上就是「開機」，入口這邊不提供刪除/隱藏（要刪虛擬機本身請到虛擬機管理頁）；
    腳本起的虛擬機才走入口自己的記錄：執行中刪除 = 隱藏，停著可以真刪。
    應用跑在容器裡時（c00 桌面），宿主的根在 `/host`：路徑都從 `/host` 認，宿主的 qemu 靠宿主的
    `ld.so` + 宿主的程式庫目錄跑起來（容器與宿主 glibc 不同），宿主 pid 命名空間與容器共用
    （`--pid=host`）所以 `kill()` 直接生效；開機前會順手補出 socket 目錄（例如
    `/run/ServerToolbox`），省得 QEMU 一上來 bind 就失敗
  - **每張卡片都自帶「刪除」** — 手動卡片、動作卡片按一下就從 `portal.toml` 刪掉；**掃出來的連接埠
    卡片（真的在監聽）刪除 = 隱藏**，只是不再顯示，不會停掉那個服務（工具箱是唯讀的）。隱藏的卡片會在
    「服務入口」下面顯示成「已隱藏 N 張（點此恢復）」，點一下全部回來。
  - **資源卡** — CPU（兩次 `/proc/stat` 取樣算區間佔用）、記憶體（`MemAvailable`）、磁碟最滿的卷（同一個區塊裝置只算一次）
  - **連接埠速查表** — 表**由掃描生成**：只列本機真的在監聽的連接埠，每一列的名稱與用途都是依行程認出來的
    （服務沒在跑的條目不進表 —— 想留著建卡片請用「新增卡片」）。列尾依機器補上現算的資訊：沒有 IPMI 就不出現，
    Dell 才寫「iDRAC（型號）」，其他只寫「帶內 IPMI（IPMI/BMC）」；跑著的 QEMU 虛擬機把「這一列屬於哪台虛擬機」
    補到對應的連接埠列上（網頁 / VNC / 轉發口都從這台機器現掃，「第幾台虛擬機用 6090」那種號碼是某台機器的
    私有約定，不寫死）。
    **在任一列按右鍵可以直接建立卡片**：一列只有一個連接埠就直接建；一列有多個連接埠（同一個行程開了好幾個口，
    例如 Samba 的 445 / 139）會列出來讓你挑，也可以「全部建立」。表上的名稱與說明會直接帶進卡片，
    卡片建成手動的，服務停了卡片也留著。已經有卡片的連接埠不會重複建，選單改成「編輯卡片」。
    外接 BMC 這類外鏈不是本機連接埠，屬於某台機器的設定 —— 寫成 `portal.toml` 裡的卡片，不進這張表。
  - **網頁版（8088）** — 同一份資料層的瀏覽器版本，樣式與互動照原來那個 nginx 入口：深色漸層底、
    卡片頂端一道 accent 色、狀態圓點呼吸、右上角抓手**拖動排序**（放開即存，另有「恢復預設順序」）。
    效能卡（CPU / 記憶體 / 磁碟）與服務卡在**同一個網格**裡，效能卡也能拖到服務卡片後面。
    工具箱自己起 HTTP 服務，預設 `http://<本機IP>:8088`，不依賴 nginx、也不依賴靜態檔案；
    頁面每 10 秒拉一次 `/api/state`。順序 POST 到 `/api/order` 後寫進 `portal.toml` 的 `order`，
    所以換瀏覽器、換裝置看到的順序一致（原來那版只能存在本機 localStorage）。
    8088 被佔用（例如本機那個 nginx 入口還在跑）時不會假裝啟動：桌面頁寫明原因並每 5 秒重試，
    也可以點「停掉 nginx 入口」把宿主上的 pod `portal` 停掉並刪除（有確認框，逐條列出要跑的指令）。
    連接埠在 `~/.config/ServerToolbox/portal.toml` 的 `[web]` 裡改（`enabled` / `port`）。
    **網頁標題也可設定**：`[web] title = "家裡的服務入口"` —— 瀏覽器分頁與頁面大標題都換掉，
    不寫就還是「服務入口」（改完重新整理頁面即可，不用重啟）。
    「只看網頁服務」**預設勾選**，網頁版跟著它少列卡片（取消勾選兩邊一起多出來）——
    留的是已知 HTTP 的連接埠與手動卡片，SSH / VNC 原生連接埠這些不進卡片。
  - **DSH 的 token：輸密碼解鎖（桌面頁與網頁版都有）** — DSH 的位址是 `…/?token=…`，
    token 每次啟動都變。卡片上先顯示打碼版（前 4 後 4），點「解鎖 token」輸入**目前使用者的
    登入密碼**（預設 `cody`，可在 `[gate] user` 改），驗證通過後卡片裡換成完整 token、
    「打開」自動帶上 `?token=…`，「複製」也複製帶 token 的位址。
    密碼驗證走宿主 `/etc/shadow`（永遠是最新的登入密碼；讀不到時退回入口那份
    `.dshpasswd`），token 從 DSH 自己的日誌（最後一條 `token=`）或入口的 `dsh.token` 讀。
    密碼與 token 只在記憶體裡過一遍，不落盤；網頁版的解鎖只在目前頁面有效，重新整理就沒了。
    網頁版的解鎖介面連錯 5 次會 429 一分鐘。
  - **對外位址（多網卡）** — 頁面上的「對外位址」是**可編輯下拉框**：列出本機所有 IPv4（還有
    「自動」），選一張或直接輸入。自動挑的那個不一定是你連得到的那張 —— 這台機器就有
    `wlp4s0 10.0.1.221`（WiFi）與 `tun0 10.126.126.2`（通道）兩張，預設會挑到前者。
    選對之後，卡片上的位址、網頁版位址、`/api/state` 的 `host` 全都跟著變；存在 `[web] host`。
- **📋 日誌管理** — 應用程式日誌 + 系統日誌檢視
- **📂 檔案掛載** — 磁碟裝置掛載管理
- **📁 NAS** — 挑選分割區、拉線：mdadm 組成 RAID 匯出 iSCSI，mergerfs 把幾個分割區併成一個目錄，或鏡像存兩份後走 SMB
  - 參數分三頁（從左到右就是做事的順序）：**「RAID 帶區卷」**（名稱、條帶粒度、寫入策略、
    兩份副本、合併目錄 —— 磁碟怎麼拼全在這一頁）、**「檔案共享服務」**（iSCSI / SMB，
    卷怎麼交出去）、**「擴充服務」**。陣列設定不再堆在標籤頁上方，也不再有一個點不動的
    「RAID 掛載目錄」單選
  - **點擊此按鈕一鍵安裝相依的元件** — 頁面最上方的整條橘黃色通欄按鈕，認得 `dnf` /
    `apt-get` / `pacman` 三家：先跳出確認對話框（缺什麼 → 要裝哪些套件、會跑哪幾條命令，
    裝不了的就老實說裝不了），接著要 sudo 密碼，套件管理器的輸出會即時顯示在介面上的
    日誌區；裝失敗就把它的原話貼給你，不會假裝成功
  - 裝齊之後，按鈕與右上角那句「缺少：…」會一起消失；之後再缺東西時，任何一次重新整理
    都會讓它們回來
  - `configfs` 沒掛載、核心裡沒有 LIO 模組、nasrs 引擎不在 — 這幾樣**裝套件補不了**，
    所以刻意不寫進「缺少：…」裡（否則就會出現「按鈕不見了卻還在提示缺東西」這種自相
    矛盾的畫面），而是另外寫在匯出頁的下方，並附上現成的處置命令；而且只有在 iSCSI
    匯出這條路上才會提到它們
  - 套件名依各家的叫法給（Debian/Ubuntu 是 `targetcli-fb`、`samba-common-bin`；Arch 官方
    倉庫裡沒有 targetcli，就不塞 AUR 套件來騙畫面）
  - **mergerfs 合併目錄（第三方 FUSE）** — 選 ≥2 個分割區：source 就是它們**已有的掛載點**，
    mergerfs 把這些目錄併成 `/mnt/<名稱>` 一個目錄。不建大檔、不碰分割區、不抹資料，
    一般使用者權限就夠。可用容量 = **各分割區剩餘空間之和**。
    - **它不是 RAID0**，介面也不叫它 RAID0：一個檔案整個落在一個分割區上，沒有條帶；
      一顆盤壞掉，丟的是那顆盤上的檔案，不是整卷。這一行說明常駐在框裡，不藏進 tooltip。
    - 唯一需要你選的參數是**寫入策略**（新檔案落到哪個分割區）：最空閒優先（mfs，預設，
      各盤使用率均衡）、順序填滿（eol，帳好算但第一顆盤承擔全部寫入）、最緊優先（lfs）。
      選完立刻在狀態欄寫清後果。原本「條帶粒度」那一欄對 mergerfs 整欄收掉。
    - 頁頂的**一鍵安裝會依系統能力選路**：apt 系倉庫裡有現成的套件，直接 `apt-get install`；
      openEuler / Fedora 的倉庫裡沒有（實測 `dnf list --available mergerfs` 回報
      `No matching Packages`），Arch 只在 AUR —— 那兩家它會**從原始碼編一個**：抓 Debian pool
      的 `mergerfs_*.orig.tar.gz`，`make -j` 後 `strip`，裝到 `/usr/local/bin/mergerfs`。
      編得動是因為 mergerfs 的原始碼自帶 vendored libfuse（作者改過的 fork，Makefile 裡先
      編成 `libfuse.a` 再靜態鏈進去），所以**不需要發行版的 fuse3 開發標頭** —— 那正是
      openEuler 上裝不上的那一類套件。只要 g++（C++17）、make、curl。約 1.2 MB，編完
      `--version` 自檢。（同一支腳本也單獨留著：`packaging/build-mergerfs.sh`。）
    - 編不出來不會裝成假象：確認框先列出會跑的每條命令，失敗的原話貼進日誌框；
      `--version` 跑不通就整條算失敗。
    - 出口只有 SMB（它交出來的是目錄，沒有區塊裝置可匯出 iSCSI）。掛載合併目錄是 mergerfs 自己的
      動作，在「RAID 帶區卷」頁裡點「掛載合併目錄」，跟參數放在一起，不再是一個匯出單選。
  - **軟體鏡像 RAID1（`nasrs mirror`）** — 選剛好兩個分割區：兩邊都是完整的目錄副本，
    拜訪者讀其中一份。這是三條路線裡唯一**現在就能用到底**的一條 ——
    不要 root、不要核心模組、不要 NBD/LIO，連同步本身都不走 pkexec
    - 可用容量是**一份**，不是兩塊加總。兩份落在同一塊盤上時紅字說清後果（這塊盤
      一壞，兩份一起沒 = 零冗餘），右邊給一個「知道了」：點了就放行同步與查副本，**整行紅字
      也跟著收起來**（那句「壞盤時照樣一起沒」已經進了狀態列；換分割區組合時它會自己回來）。
      **不硬性擋死** —— 拿它當同一塊盤上的備份目錄是正當用法，防誤刪有用、防壞盤
      沒用，介面不該替使用者決定他不需要一份拷貝。確認記的是**這一對分割區**，換
      分割區組合就要重新確認（用布林記的話，一次無關的確認會永久放行最該擋的那條）；
      每 5 分鐘那個定時同步也過同一道閘。成員數量不是 2 這條**不給**「知道了」：
      誰是主、壞了頂哪份都沒定義，點一下不會讓語義變清楚。
    - 同步**只增不刪**：主網誤刪的檔案不會跟著同步過去。要清掉副本上多出來的，
      得單獨勾選，並且和建陣列一樣手輸卷名確認
    - 出口只有 SMB（它交出來的是目錄，不是區塊裝置）；可以選對外讀主副本還是副本网，
      讀副本网時共享**強制唯讀** —— 拜訪者寫進去的东西會被下一次同步無聲蓋掉，
      那比一開始就不給寫更糟
  - **根分割區與 /boot 不擺上盤位** — 承載 `/`、`/boot`、`/boot/efi` 的分割區（包含 LVM / 加密卷
    底下真正的那個分割區）根本不列為候選：根分割區進 mergerfs 會把系統目錄併進合併卷，
    `/boot` 被抹掉機器就起不來。應用跑在容器裡時看的是宿主的掛載表（`/host/proc/1/mounts`），
    不然內層容器只看得到自己的 overlay 根，這條判據會靜默失效。
  - **盤位下面的彩線** — 已經在陣列/合併卷裡的分割區，盤位底下畫一條該陣列的橫線；
    同色 = 同一套卷，滑鼠移上去寫出是哪一套，面板下面還有一行同色圖例。
    三條路線各按自己的證據探測：mdadm 讀 `/proc/mdstat`；mergerfs 翻它自己行程的
    argv（掛載表裡只剩 source 的 basename —— 實測 `/vol1:/vol2` 掛上之後
    `/proc/mounts` 裡是 `vol1:vol2`，路徑只在行程 argv 裡）；鏡像看
    `<掛載點>/<卷名>.nas-mirror` 目錄本身（nasrs 不寫狀態檔）。
    只畫、不攔人：鏡像與合併卷本來就可以共用分割區，能不能選仍由 `Nas::judge` 判；
    但線畫出來之後，就不會再有「我以為這兩個分割區還是空的」這種選擇。

## 在容器裡跑（Podman / Docker）

程式啟動時認一次自己在不在容器裡，在的話彈一個警告框：「容器環境下部分功能將無法正常使用」。
這句話必須**彈出來**而不是寫在某個頁面裡 —— 容器裡失效的方式是「看起來一切正常」：
讀到的磁碟、行程、埠號都是容器自己的那一份，無聲無息。實測的例子就在眼前：容器裡
`/proc/mounts` 的根是 overlay，宿主的 `/` 與 `/boot` 根本不在表裡，NAS 頁一度把
承載根分割區的那塊盤當成可選成員擺了出來。

- **憑什麼說在容器裡**（依據列在彈窗的「顯示判定依據」裡，不空口說一句）：
  `/run/.containerenv`（Podman 留的）、`/.dockerenv`（Docker 留的）、環境變數
  `container=`、以及**我們自己那個 `/`** 是不是容器儲存裡的 overlay 層。
  最後一條只認根那一行：宿主自己的 `/proc/self/mountinfo` 裡本來就有正在跑的容器
  留下的 overlay 行（本機實測 4 行），籠統地搜「有沒有 containers/storage」會讓
  在宿主上直接跑的人也被警告「你在容器裡」
- **警告裡說清這台機器上具體哪幾塊不可信**，按當場實測的來，不是背清單：
  宿主根沒掛在 `/host` → 磁碟／掛載那幾頁列的是容器自己的裝置；與宿主不共用 PID
  命名空間 → 虚機管理、服務入口、狀態儀表看到的是容器裡的行程與埠號；
  `/dev/kvm` 開不了 → 虚機起不來；容器裡沒有 systemd → 服務控制沒有對象可管。
  共用 PID 命名空間這件事，讀宿主的 `/proc/1/ns/pid` 認不出來（那是 magic symlink，
  讀別人的要 ptrace 權限，實測 `--privileged` 也 `Permission denied`），於是退一步
  看自己的 ns inode 是不是初始 PID 命名空間那個 `4026531836`；這條只會在「宿主自己
  也是容器」時偏保守（報成沒共用），不會反過來騙人
- **`--daemon`（無介面）時寫進 stderr**，`QT_QPA_PLATFORM=offscreen`（無頭自檢）時也寫
  stderr —— 那種場合彈模態框只會把主迴圈卡在一個誰也看不見的框裡
- **每次都彈，不記「不再提示」**：這個程式平時的跑法就是那個 rootful 桌面容器，
  記了之後沒人會再看見這句話，而它說的事情每次啟動都還是真的

## 相依套件

- Qt6 (Core, Widgets)
- emoji 字型（介面圖示用；多數發行版預設不附，少了圖示會顯示成 `□`，見「emoji 字型」）
- toml++（C++17 的 TOML 解析程式庫，已內含）
- QEMU（執行期需要，虛擬機管理要用）
- `systemd`（服務管理需要）

## 建置

```bash
# 安裝相依套件 (Arch Linux / Manjaro)
sudo pacman -S qt6-base cmake gcc

# 建置
mkdir build && cd build
cmake ..
make -j$(nproc)

# 執行
./server-toolbox
```

## 設定檔

虛擬機設定存放在 `~/.config/ServerToolbox/vms.toml`，使用 TOML 格式。

## 無介面執行（`--daemon`）

入口網頁版可以單獨跑：不開視窗、不需要 `DISPLAY`，只有那個 HTTP 服務。

```bash
server-toolbox --daemon --config /etc/servertoolbox/portal.toml
```

- 行為與介面裡那套完全一致（同一份 `PortalData` / `PortalWebServer`）：卡片、拖動順序、
  動作按鈕、密碼驗證、DSH token 都在，只是沒有圖形介面 —— 改卡片就改那個 TOML。
- `--config <檔案>` 指定入口設定（`--daemon` 與介面模式都認）。不給就用預設的
  `~/.config/ServerToolbox/portal.toml`（容器裡是宿主的 `c00-app/config`）。
- 連接埠被佔不會退出：日誌寫明原因（`The bound address is already in use`），每 5 秒重試，
  對方一停就接管 —— 和介面版同一個行為。
- `SIGTERM` / `SIGINT` 正常結束，可以直接交給 systemd：

```ini
# /etc/systemd/system/server-toolbox-portal.service
[Unit]
Description=Home Server Toolbox portal (web only)
After=network-online.target

[Service]
ExecStart=/usr/local/bin/server-toolbox --daemon --config /etc/servertoolbox/portal.toml
Restart=on-failure
# 使用者名稱依需要改：驗證入口動作密碼會讀宿主 /etc/shadow，讀不到會退回
# ~/portal/secrets/.dshpasswd；呼叫 IPMI 還需要 sudoers 白名單。
User=root

[Install]
WantedBy=multi-user.target
```

`--help` 列出全部參數（`--health-daemon`、`--reboot` 這些內部用的也在裡面）。

## 看門狗自動重新開機

本工具提供 `servertoolbox-watchdog` 系統服務（root 權限，開機自動啟動）。它會定期偵測 nginx
連接埠；一旦 nginx 拒絕連線，立刻對 SSH 做**協定交握**驗證。當 **nginx 拒絕連線且 SSH 無法完成
交握**（連線被拒、卡住不回應或逾時，也就是使用者的程式空間出問題但核心還在）時，會自動重新
開機。

- SSH 的健康判定以收到 `SSH-...` 協定識別字串為準，而不只是 TCP 是否連通：sshd 卡死或系統掛起
  時，核心仍可能替監聽的 socket 完成三次交握，只看連接埠會漏判。
- 觸發前會檢查**重新開機冷卻期**（`cooldown_sec`），避免頻繁重開。
- 重新開機採**分層降級**：先試 `systemctl reboot`（正常重開），若 15 秒內系統仍無回應，就透過
  核心的 **Magic SysRq**（`sync → umount → reboot`）硬重開，繞過所有使用者程式空間。
- 在「狀態」頁面點 **🛡 安裝看門狗** 即可設定並安裝該服務。安裝對話框裡可以勾選 **同時設定
  核心層當機偵測**，沿用同一次 sudo 密碼一併完成；也可以設定 **機器中途休息**（每週排程的
  正常重開，見下一節）；另外還有 **🔄 測試硬重開** 按鈕與 **♻️ 關閉核心偵測** 入口。

### 核心層當機偵測

安裝看門狗時可以一併啟用核心層當機偵測（寫入 `/etc/sysctl.d/95-servertoolbox-hang.conf`，隨時可用
「♻️ 關閉核心偵測」移除）：

- `softlockup_panic` / `hardlockup_panic` / `panic_on_oops`：CPU 鎖死（硬鎖死走 NMI，關中斷也偵測
  得到）或核心 oops 時觸發 panic，搭配 `kernel.panic = 10` 在 10 秒後自動重開。
- `kdump`：當機時由 crash kernel 把 vmcore 與核心日誌擷取到 `/var/crash/`（`crashkernel` 的記憶體
  已在開機參數中預留）。
- `hung_task_panic`（預設關閉）：程序卡在 D 狀態超過 120 秒也自動重開；對磁碟 / IO 卡死最有效，
  但可能因為合法的大 IO 而誤重開，需要時再勾選。

> 說明：核心層偵測依賴核心自己的偵測執行緒還能跑；若整台機器完全凍結（連 NMI 都進不去），
> 仍需要硬體看門狗或外部的斷電重啟。

### 機器中途休息（每週排程的正常重開）

安裝看門狗時可以勾選 **機器中途休息（每週排程的正常重開）**：選取每週的休息日（星期一…
星期日，可多選）與一個時間區段（`HH:mm → HH:mm`），看門狗會在**進入該區段的第一個檢查週期**
自動重新開機，用途是在離峰時段讓機器「休息一下」。

- 走正常重開（`systemctl reboot`），15 秒沒生效就退回核心層的 Magic SysRq 硬重開。
- 每個休息日最多觸發一次：執行日期會寫進設定檔的 `rest_last_run`，重新開機後守護程式隨開機
  自動啟動，不會在同一個視窗裡迴圈重開。
- 開始時間晚於結束時間代表**跨午夜的時間區段**（例如 22:00 → 02:00，歸屬開始那一天）。
- 設定項在 `~/.config/ServerToolbox/health.toml`：`rest_enabled`、`rest_days`（ISO 星期，1 = 星期一
  … 7 = 星期日）、`rest_start`、`rest_end`、`rest_last_run`。

### 強制重新開機的命令列參數

`server-toolbox` 支援 `--force-reboot` 參數，會直接執行上述的核心層硬重開（需要 root 權限）：

```bash
sudo server-toolbox --force-reboot
```

> 說明：`--force-reboot` 透過寫入 `/proc/sys/kernel/sysrq` 觸發重開，只對核心還能回應時有效；
> 非 root 下會因為權限不足而失敗，不會觸發。

## 安裝到本機

執行 `build-install.sh` 會自動安裝系統相依套件、編譯，並把程式安裝到 `~/.local/bin`：

```bash
./build-install.sh
# 或（第一次安裝相依套件時）
sudo ./build-install.sh
```

安裝後透過 `~/.local/bin/server-toolbox` 執行。若該路徑不在你的 `PATH` 裡，可以執行
`export PATH="$HOME/.local/bin:$PATH"`。

## emoji 字型

介面裡的 📊💾🖥️📂⚙️ 等圖示是 Unicode emoji，由字型渲染。**多數發行版預設不附 emoji 字型**
（Ubuntu server 完全沒有，`fc-list | grep -ci emoji` 得到 0），圖示會渲染成 `□`。

裝上字型通常還不夠 — 還需要 fontconfig 的 emoji 通用名稱改寫規則，它是由套件 maintainer script
安裝的。只解開字型檔（`dpkg-deb -x`）而沒跑安裝腳本時規則缺失，症狀是 `fc-list` 列得出字型、
`fc-match emoji` 也正常，但依字元比對仍然拿不到 emoji 字型。

```bash
sudo apt install fonts-noto-color-emoji    # Debian/Ubuntu
sudo pacman -S noto-fonts-emoji            # Arch
# 沒有 sudo 時：字型放 ~/.local/share/fonts/，再補一條 fontconfig 規則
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

驗證要用 Qt 自己的判準，別用 `fc-match <字元>` — 那個命令列不做 charset 比對，只能證明字型沒
被索引，不能證明渲染時會不會缺字：

```cpp
QFontMetricsF fm(QFont());        // 真實 fallback 鏈下的覆蓋狀況
fm.inFontUcs4(0x1F4CA);           // true = 畫得出來
```

`U+FE0F`（變體選擇字元）在 `inFontUcs4` 下恆為 false，這是正常的 — 它本來就不該有字形。實測
它在 Qt 裡也不會畫成方塊，程式裡保留 `⚠️` `▶️` 這類附帶 FE0F 的寫法是安全的。

AppImage 已內建該字型，不受本節影響。

### LIO / iSCSI 的幾個坑（本機實證）

匯出區塊裝置要載入的是 **target_core_iblock**（= IBLOCK = `/backstores/block`），不是名字看起來
更貼切的 `target_core_file` — 後者是 FILEIO，對應 `/backstores/fileio`，載入它之後 `/backstores/`
底下根本不會出現 `block`。

| 模組 | modinfo description | 對應的 backstore |
|---|---|---|
| `target_core_iblock` | TCM IBLOCK subsystem plugin | `block`（區塊裝置） |
| `target_core_file` | TCM FILEIO subsystem plugin | `fileio`（一般檔案） |
| `target_core_user` | TCM USER subsystem plugin | `user`（使用者空間，依賴 uio） |

持久化：`targetcli saveconfig` 在 Ubuntu 上寫到 **`/etc/rtslib-fb-target/saveconfig.json`**，不是
舊文件裡的 `/etc/target/saveconfig.json`。開機復原的單元 `target.service`（`targetctl restore`）由
**python3-rtslib-fb** 提供，`targetcli-fb` 只裝 `targetclid.service/socket` — 只裝 targetcli 不會有
自動復原。

自研 RAID0 那條（`nasrs serve` + `raid.rs` + `nbd.rs`）已整條刪除，這一欄改用第三方
**mergerfs**。刪掉的理由就是下面這段：匯出成區塊裝置要 loop/NBD + root + 核心模組，而更省事
的那條路不存在 —— crates.io 上 `tcmu`/`libtcmu`/`tcmu-rs` 全部不存在，GitHub 上只有兩個多年
未更新的實驗倉庫，自己裸寫 uio + netlink 是以「週」為單位的工作量。`serve` 算完佈局就退出碼 3，
從未端到端跑通過，所以介面裡那一欄長期老實寫著「引擎未實作」。mergerfs 是別人已經寫完、並躺在
發行版倉庫裡的東西，代價是它給的是目錄而不是區塊裝置：這一欄因此不聲稱條帶，也不聲稱冗餘，
可用容量是各分割區剩餘空間之和。

鏡像那條是另一回事，走 `nasrs mirror`：純使用者態的**單向**複製 ——
先寫暫存檔、`sync_all`、再 `rename`，mtime 用 `utimensat` 保住，所以第二輪只複製真的變過的
檔案。不一致一律以主網為準，**不比時間戳**（時鐘不可信）。它不碰 FUSE、不碰 NBD、也不碰 LIO，
所以上面那堆匯出層的坑完全不在它的路徑上。nasrs 現在只做這一件任務。

## 打包成 AppImage

字型已隨套件（約 27 MB）。`EMOJI_FONT=none` 可以去掉字型（省下 9.5 MB），
`EMOJI_FONT=/path/to.ttf` 可以指定別的字型。

一條命令產出單檔可執行檔（免安裝，複製到別的 x86_64 Linux 上直接跑）：

```bash
./packaging/build-appimage.sh
# → dist/server-toolbox-1.1.0-x86_64.AppImage
VERSION=1.2.0 ./packaging/build-appimage.sh     # 自訂版本號
```

適用範圍是**有 X / GL 的桌面機器**，不是無頭伺服器：libGL、libEGL、X11 依通行作法留給宿主，
所以在沒裝 GL 的伺服器上跑（本機 openEuler 26.09 就是）會停在
`libEGL.so.1: cannot open shared object file`。要在這類機器上跑，用容器映像檔
（`Containerfile`，裡面附了 mesa 與 libglvnd）。

打包範圍：程式本體 + `llama-proxy` + **`nasrs`（自研鏡像引擎）** + **Qt 自己的函式庫與外掛**
（core/gui/widgets/network/dbus、xcb / wayland 平台外掛、imageformats），外加
**`libproxy`**（QtGui 的直接依賴，14 KB，伺服器發行版常不裝）。
**mergerfs 有兩種來源，都按「同目錄 → ../lib → /usr/local/bin → /usr/bin → PATH」找**：
apt 系裝發行版的套件；dnf/pacman 系由一鍵安裝從原始碼編一個（`packaging/build-mergerfs.sh`，
靜態鏈 vendored libfuse，不依賴發行版的 fuse3），編出來可以放程式旁邊（同目錄），
也可以留在 `/usr/local/bin`。它不隨 AppImage 發佈 —— 編它要 g++/make，包裡帶一份
等於把發行版的活提前幹完，還多一份要跟著 glibc 走的產物；FUSE 掛載助手與核心 fuse
模組也跟系統走。libc、libGL、X11、ICU
等系統函式庫一律不打包進去 — AppImage 的通行作法是依賴宿主端既有的系統函式庫，把 glibc 包進去
反而會在別的發行版上當掉。

自我檢查做三件事，沒一件是「打包機上能跑」：
1. AppDir 結構（AppRun / desktop / 圖示 / Qt 函式庫 / 平台外掛 / emoji 字型 / nasrs）；
2. **依賴閉合**：把包內 `usr/lib` 當成唯一的庫路徑，看誰還 `not found`（白名單裡的系統函式庫
   過濾掉，剩下的就是真缺口）；
3. AppRun 必須把包內 `usr/lib` 寫進 `LD_LIBRARY_PATH` —— 少了這一行，在裝了 Qt 的機器上
   照常起（用的是系統 Qt，捆绑那份白打），到沒裝 Qt 的機器上才炸。

`nasrs` 少了會**直接終止打包**：少一個引擎屬於「產出一個殘廢包」— 包照常啟動，介面只在選自研
引擎時說一句「引擎不在程式旁邊」，靠啟動自我檢查是發現不了的。真的要打一個不含自研引擎的包，
設 `ALLOW_MISSING_NASRS=1`。emoji 字型與授權檔的尋找同時認 Debian 和 RPM 兩種佈局
（`/usr/share/fonts/truetype/noto/` 與 `/usr/share/fonts/google-noto-emoji/`、
`/usr/share/licenses/…`），在 openEuler 上打出來的包字型是齊的。

跑之前需要一次 appimagetool：

```bash
curl -L -o build/appimagetool \
  https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
chmod +x build/appimagetool
```

在**沒有 FUSE 的環境**（容器、CI）裡跑 AppImage 或 appimagetool，加上
`export APPIMAGE_EXTRACT_AND_RUN=1` 繞開掛載。

## 更新上方的截圖

最上面那張圖是 `app_shot` 在無頭環境渲染出來的，改了介面後依下面的方式重新產生：

```bash
cmake -S . -B build -DENABLE_THEME_SHOT=ON && cmake --build build -j
QT_QPA_PLATFORM=offscreen ./build/app_shot          # → build/app_main.png
cp build/app_main.png doc/img/screenshot.png        # 上方的主畫面用這張
```

`app_shot <n>` 渲染第 n 個導覽頁（例如 `./build/app_shot 2` 出儲存管理）；第三個參數是捲動
像素，`./build/app_shot - 230` 可以用來看頂欄的毛玻璃 — 靜態的首屏時玻璃背後只有頁面邊距，
捲動起來才看得出模糊。

截圖前先確認 emoji 字型可用，否則圖示會全是 `□`，見上一節。

## 授權

MIT + NO CLAUDE 授權條款（MITNC-1.0），詳見 [LICENSE](LICENSE) 檔案。在 MIT 授權的基礎上明確排除 Anthropic/Claude 相關方（含 Claude 系模型與產品、爬蟲、訓練管線），禁止其以任何形式使用、訓練或數據探勘本作品。
