//! 镜像（RAID1）的元数据 —— sidecar 文件。
//!
//! 镜像唯一的历史证据原本就是目录名 `<挂载点>/<卷名>.nas-mirror`：Qt 靠扫这个目录
//! 认出一台机器上有几份镜像（`nascontroller::existingArrays` ③ 段）。目录名只说得出
//! "卷名 + 哪个挂载点"，说不出**谁是主、谁是副本、删不删多余文件、定不定时同步**
//! —— 那些是底部 RAID 页要回读的设置。
//!
//! 所以 `--once` 真跑一轮之后，在**主网目录旁边**写一份 sidecar：
//! `<主挂载点>/<卷名>.nas-mirror.meta.json`，记下这一轮用的组合。Qt 刷新时读到它，
//! 就能把关联的两个分区自动选中、把设置回读到底部 RAID 页。
//!
//! 只写不读：读它的是 Qt 的 QJsonDocument，本 crate 不解析。手写序列化、零依赖 ——
//! 拉进 serde 等于让一次 `cargo update` 有机会改变"元数据落盘"这件事。
//!
//! 落盘用"临时文件 + rename"，与 sync.rs 同一个理由：半截的 meta.json 会让 Qt 那边
//! QJsonDocument 直接解析失败，界面就变成"镜像认不出来"。

use std::fs;
use std::path::Path;

/// sidecar 后缀：`<卷名>.nas-mirror` + `.meta.json`。扫目录的 Qt 代码认这个尾巴。
pub const META_SUFFIX: &str = ".nas-mirror.meta.json";

/// 一份镜像的组合。字段是 Qt 那边回读底部 RAID 页要的。
pub struct MirrorMeta<'a> {
    pub volume: &'a str,
    pub primary: &'a str,      // 主网目录（canonical，与 nasrs 执行用的一致）
    pub secondary: &'a str,    // 副本目录
    pub delete_extras: bool,
    pub auto_sync: bool,       // 每 5 分钟定时 —— Qt 的 UI 状态，nasrs 自己不知道
}

/// 一行 JSON 里的字符串转义。只用到 `"` 与 `\`：路径里不会出现控制字符，
/// 但少转义一个 `"` 就让 QJsonDocument 解析失败。
fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 4);
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out
}

pub fn serialize(m: &MirrorMeta) -> String {
    format!(
        "{{\"volume\":\"{}\",\"primary\":\"{}\",\"secondary\":\"{}\",\
         \"delete_extras\":{},\"auto_sync\":{}}}\n",
        json_escape(m.volume),
        json_escape(m.primary),
        json_escape(m.secondary),
        m.delete_extras,
        m.auto_sync,
    )
}

/// sidecar 的路径：由主网目录（`<挂载点>/<卷名>.nas-mirror`）推出同目录的
/// `<挂载点>/<卷名>.nas-mirror.meta.json`。主网目录名不是 `<卷名>.nas-mirror`
/// 形状时返回 None —— 那种目录不是本页建的镜像，不该给它补元数据。
pub fn sidecar_path(primary_dir: &Path) -> Option<std::path::PathBuf> {
    let leaf = primary_dir.file_name()?.to_str()?;
    if !leaf.ends_with(".nas-mirror") {
        return None;
    }
    let name = format!("{leaf}.meta.json");
    Some(primary_dir.parent()?.join(name))
}

/// 写 sidecar：临时文件 + rename。返回 Err 是给用户看的一句话（本轮同步已成功，
/// 元数据没落盘只影响"下次能否自动回读"，不能把已完成的同步报成失败）。
pub fn write_sidecar(primary_dir: &Path, m: &MirrorMeta) -> Result<(), String> {
    let target = sidecar_path(primary_dir)
        .ok_or_else(|| "主网目录不是 <卷名>.nas-mirror 形状，写不了元数据".to_string())?;
    write_sidecar_at(&target, m)
}

/// 元数据的落点，两种形态：
///   · 主目录叫 `<卷名>.nas-mirror` → 放在它**旁边**（`<挂载点>/<卷名>.nas-mirror.meta.json`），
///     不进同步内容；
///   · 其它（合并卷根目录这类"整个目录就是主副本"）→ 放在它**里面**
///     （`<主目录>/<卷名>.nas-mirror.meta.json`）。这一份会跟着同步到副本 ——
///     那正是想要的：副本那边也认得出这份镜像是什么、主副本在哪。
pub fn sidecar_path_for(primary_dir: &Path, volume: &str) -> Option<std::path::PathBuf> {
    let leaf = primary_dir.file_name()?.to_str()?;
    let shaped = format!("{volume}.nas-mirror");
    if leaf == shaped {
        return Some(primary_dir.parent()?.join(format!("{leaf}.meta.json")));
    }
    Some(primary_dir.join(format!("{shaped}.meta.json")))
}

/// 写 sidecar 到指定路径（临时文件 + rename）。
pub fn write_sidecar_at(target: &Path, m: &MirrorMeta) -> Result<(), String> {
    let parent = target.parent().ok_or_else(|| "元数据没有父目录".to_string())?;
    let file_name = target.file_name()
        .ok_or_else(|| "元数据没有文件名".to_string())?
        .to_string_lossy()
        .to_string();
    let tmp = parent.join(format!(".{file_name}nastmp"));
    if tmp.exists() {
        let _ = fs::remove_file(&tmp);
    }
    fs::write(&tmp, serialize(m))
        .map_err(|e| format!("写元数据临时文件 {} 失败：{e}", tmp.display()))?;
    fs::rename(&tmp, target)
        .map_err(|e| format!("元数据改名 {} -> {} 失败：{e}", tmp.display(), target.display()))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;

    fn sandbox(tag: &str) -> PathBuf {
        let p = std::env::temp_dir().join(format!("nasrs-meta-{}-{}", std::process::id(), tag));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        p
    }

    #[test]
    fn serialize_is_valid_json_shape() {
        let m = MirrorMeta {
            volume: "nas",
            primary: "/mnt/d1/nas.nas-mirror",
            secondary: "/mnt/d2/nas.nas-mirror",
            delete_extras: false,
            auto_sync: true,
        };
        let s = serialize(&m);
        assert!(s.contains("\"volume\":\"nas\""));
        assert!(s.contains("\"delete_extras\":false"));
        assert!(s.contains("\"auto_sync\":true"));
        // 布尔值不带引号：Qt 用 toBool() 读，写成 "false" 会被当字符串
        assert!(!s.contains("\"false\""));
    }

    #[test]
    fn sidecar_path_follows_mirror_leaf() {
        let dir = PathBuf::from("/mnt/d1/nas.nas-mirror");
        let sp = sidecar_path(&dir).unwrap();
        assert_eq!(sp, PathBuf::from("/mnt/d1/nas.nas-mirror.meta.json"));

        // 非镜像目录名：不补元数据
        assert!(sidecar_path(&PathBuf::from("/mnt/d1/plaindir")).is_none());
        // 粘在前缀上的尾巴（.nas-mirror 出现在结尾但不带卷名）也要拒：
        // "x.nas-mirror" 卷名是 "x"，合法；这里只测不是目录的情况。
        assert_eq!(sidecar_path(&PathBuf::from("/mnt/x.nas-mirror")).unwrap().file_name().unwrap(), "x.nas-mirror.meta.json");
    }

    #[test]
    fn write_sidecar_is_atomic_and_readable() {
        let root = sandbox("atomic");
        let primary = root.join("nas.nas-mirror");
        std::fs::create_dir_all(&primary).unwrap();
        let m = MirrorMeta {
            volume: "nas",
            primary: primary.to_str().unwrap(),
            secondary: "/mnt/d2/nas.nas-mirror",
            delete_extras: true,
            auto_sync: false,
        };
        write_sidecar(&primary, &m).unwrap();
        let sp = sidecar_path(&primary).unwrap();
        let txt = std::fs::read_to_string(&sp).unwrap();
        assert!(txt.contains("\"delete_extras\":true"));
        // rename 之后不该留下临时文件（listing 会跳过 .nastmp，但残留说明逻辑错了）
        let leftover = std::fs::read_dir(&primary)
            .unwrap()
            .filter_map(|de| de.ok())
            .filter(|de| de.file_name().to_string_lossy().ends_with("nastmp"))
            .count();
        assert_eq!(leftover, 0, "不该留下 .nastmp 临时文件");
        std::fs::remove_dir_all(&root).unwrap();
    }
}
