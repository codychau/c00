// 目录级镜像（软件 RAID1）的**规划**部分 —— 纯计算，不碰文件系统。
use std::collections::BTreeMap;
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    pub rel: String,
    pub size: u64,
    pub mtime: i64,
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Action {
    Copy { rel: String, size: u64 },
    Delete { rel: String },
}
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Plan {
    pub actions: Vec<Action>,
    pub copy_files: u64,
    pub copy_bytes: u64,
    pub extra_files: u64,
    pub extra_bytes: u64,
}
impl Plan {
    // 副本是否已与主网一致（按当前 delete_extras 语义）。
    pub fn in_sync(&self) -> bool {
        self.actions.is_empty()
    }
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PlanError {
    // 相对路径不安全（绝对路径、`..`、空段、控制字符）。
    UnsafePath(String),
    // 同一侧出现重复的相对路径。正常走目录树遍历不可能出现， 出现说明调用方给的清单本身有问题，那就整批作废而不是"挑一个用"。
    DuplicatePath(String),
}
// 相对路径是否安全。
pub fn is_safe_rel(rel: &str) -> bool {
    if rel.is_empty() || rel.len() > 4096 {
        return false;
    }
    if rel.starts_with('/') || rel.contains('\\') {
        return false;
    }
    if rel.chars().any(|c| (c as u32) < 0x20 || c == '\x7f') {
        return false;
    }
    rel.split('/').all(|seg| {
        !seg.is_empty() && seg != "." && seg != ".."
    })
}
// 把两侧的清单合成一份动作列表。`delete_extras = false` 时副本上多出来的文件只在统计里出现、不产生动作。
pub fn plan(src: &[Entry], dst: &[Entry], delete_extras: bool) -> Result<Plan, PlanError> {
    let src_map = index(src)?;
    let dst_map = index(dst)?;
    let mut p = Plan::default();
    for (rel, s) in &src_map {
        match dst_map.get(rel) {
            None => {
                p.actions.push(Action::Copy { rel: rel.to_string(), size: s.size });
                p.copy_files += 1;
                p.copy_bytes += s.size;
            }
            Some(d) => {
                if d.size != s.size || d.mtime != s.mtime {
                    p.actions.push(Action::Copy { rel: rel.to_string(), size: s.size });
                    p.copy_files += 1;
                    p.copy_bytes += s.size;
                }
            }
        }
    }
    for (rel, d) in &dst_map {
        if src_map.contains_key(rel) {
            continue;
        }
        p.extra_files += 1;
        p.extra_bytes += d.size;
        if delete_extras {
            p.actions.push(Action::Delete { rel: rel.to_string() });
        }
    }
    p.actions.sort_by(|a, b| rel_of(a).cmp(rel_of(b)));
    Ok(p)
}
fn rel_of(a: &Action) -> &str {
    match a {
        Action::Copy { rel, .. } => rel,
        Action::Delete { rel } => rel,
    }
}
fn index(items: &[Entry]) -> Result<BTreeMap<&str, &Entry>, PlanError> {
    let mut m = BTreeMap::new();
    for e in items {
        if !is_safe_rel(&e.rel) {
            return Err(PlanError::UnsafePath(e.rel.clone()));
        }
        if m.insert(e.rel.as_str(), e).is_some() {
            return Err(PlanError::DuplicatePath(e.rel.clone()));
        }
    }
    Ok(m)
}
#[cfg(test)]
mod tests {
    use super::*;
    fn e(rel: &str, size: u64, mtime: i64) -> Entry {
        Entry { rel: rel.into(), size, mtime }
    }
    fn copies(p: &Plan) -> Vec<String> {
        p.actions.iter().filter_map(|a| match a {
            Action::Copy { rel, .. } => Some(rel.clone()),
            Action::Delete { .. } => None,
        }).collect()
    }
    fn deletes(p: &Plan) -> Vec<String> {
        p.actions.iter().filter_map(|a| match a {
            Action::Delete { rel } => Some(rel.clone()),
            Action::Copy { .. } => None,
        }).collect()
    }
    #[test]
    fn new_file_is_copied() {
        let p = plan(&[e("a.mkv", 10, 100)], &[], false).unwrap();
        assert_eq!(copies(&p), vec!["a.mkv"]);
        assert_eq!(p.copy_files, 1);
        assert_eq!(p.copy_bytes, 10);
        assert!(!p.in_sync());
    }
    #[test]
    fn identical_tree_needs_nothing() {
        let a = [e("x/y.mkv", 10, 100), e("z.mkv", 20, 200)];
        let b = [e("z.mkv", 20, 200), e("x/y.mkv", 10, 100)];
        let p = plan(&a, &b, false).unwrap();
        assert!(p.in_sync(), "同一批文件换个顺序不该产生任何动作");
        assert_eq!(p.copy_bytes, 0);
    }
    #[test]
    fn size_change_is_recopied() {
        let p = plan(&[e("a.mkv", 11, 100)], &[e("a.mkv", 10, 100)], false).unwrap();
        assert_eq!(copies(&p), vec!["a.mkv"]);
    }
    #[test]
    fn same_size_different_mtime_is_recopied() {
        let p = plan(&[e("a.mkv", 10, 200)], &[e("a.mkv", 10, 100)], false).unwrap();
        assert_eq!(copies(&p), vec!["a.mkv"], "mtime 不同就不能当作已同步");
    }
    #[test]
    fn extras_are_reported_but_not_deleted_by_default() {
        let p = plan(&[], &[e("old.mkv", 5, 1)], false).unwrap();
        assert!(p.actions.is_empty(), "默认绝不删副本上的文件");
        assert_eq!(p.extra_files, 1);
        assert_eq!(p.extra_bytes, 5);
    }
    #[test]
    fn extras_deleted_only_when_asked() {
        let p = plan(&[], &[e("old.mkv", 5, 1)], true).unwrap();
        assert_eq!(deletes(&p), vec!["old.mkv"]);
        assert_eq!(p.extra_files, 1);
    }
    #[test]
    fn unsafe_paths_reject_the_whole_batch() {
        for bad in ["../escape", "/abs", "a/../b", "./a", "a//b", "a/./b", ""] {
            let one = [e("ok.mkv", 1, 1), e(bad, 1, 1)];
            assert_eq!(
                plan(&one, &[], false),
                Err(PlanError::UnsafePath(bad.into())),
                "不安全路径 {bad:?} 必须让整批作废"
            );
        }
        assert!(!is_safe_rel("a\\b"));
        assert!(is_safe_rel("a/b-c_1.0.mkv"));
    }
    #[test]
    fn duplicate_entry_is_an_error() {
        let dup = [e("a.mkv", 1, 1), e("a.mkv", 2, 2)];
        assert_eq!(plan(&dup, &[], false), Err(PlanError::DuplicatePath("a.mkv".into())));
    }
    #[test]
    fn actions_are_sorted_by_rel() {
        let src = [e("b.mkv", 1, 1), e("a.mkv", 1, 1), e("c.mkv", 1, 1)];
        let p = plan(&src, &[], true).unwrap();
        let mut rels: Vec<&str> = p.actions.iter().map(rel_of).collect();
        rels.sort();
        let got: Vec<&str> = p.actions.iter().map(rel_of).collect();
        assert_eq!(got, rels);
    }
    #[test]
    fn totals_match_the_actions() {
        let src = [e("a", 100, 1), e("b", 200, 1), e("c", 50, 1)];
        let p = plan(&src, &[e("b", 200, 1)], false).unwrap();
        assert_eq!(p.copy_files, 2);
        assert_eq!(p.copy_bytes, 150);
        let sum: u64 = p.actions.iter().map(|a| match a {
            Action::Copy { size, .. } => *size,
            Action::Delete { .. } => 0,
        }).sum();
        assert_eq!(sum, p.copy_bytes, "汇总数必须与动作列表自洽");
    }
    #[test]
    fn empty_on_both_sides_is_in_sync() {
        let p = plan(&[], &[], true).unwrap();
        assert!(p.in_sync());
        assert_eq!(p.extra_files, 0);
    }
}
