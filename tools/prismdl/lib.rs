//! C ABI wrapper around `prism-engine` + `prism-torrent` (MIT, FortoGraphy/prism-download-manager)
//! for dynamic loading by Stremio Origin Windows 11 (`libprismdl.dll`).

use std::collections::HashMap;
use std::ffi::{CStr, c_char, c_int};
use std::fs;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, OnceLock};

use prism_engine::{
    ConflictPolicy, Destination, DownloadHandle, DownloadRequest, DownloadState, Engine,
    EngineConfig, MediaKind, MediaRequest, ResumeState, Url, VariantSelection,
};
use prism_torrent::{TorrentEngine, TorrentSource, TorrentState};
use tokio::runtime::Runtime;
use uuid::Uuid;

const API_VERSION: c_int = 1;

const ST_WAIT: c_int = 0;
const ST_RUNNING: c_int = 1;
const ST_PAUSED: c_int = 2;
const ST_ERROR: c_int = 3;
const ST_DONE: c_int = 4;
const ST_GONE: c_int = -1;

#[repr(C)]
pub struct PrismDlStat {
    pub state: c_int,
    pub total: i64,
    pub done: i64,
    pub speed: i64,
    pub connections: c_int,
    pub name: [c_char; 256],
    pub path: [c_char; 1024],
    pub err: [c_char; 200],
}

#[repr(C)]
pub struct PrismDlApi {
    pub api: extern "C" fn() -> c_int,
    pub version: extern "C" fn() -> *const c_char,
    pub start: extern "C" fn(storage_dir: *const c_char, connections: c_int) -> c_int,
    pub add: extern "C" fn(
        url: *const c_char,
        dir: *const c_char,
        name: *const c_char,
        headers: *const c_char,
        id_out: *mut c_char,
        id_cap: c_int,
    ) -> c_int,
    pub pause: extern "C" fn(id: *const c_char) -> c_int,
    pub resume: extern "C" fn(id: *const c_char) -> c_int,
    pub remove: extern "C" fn(id: *const c_char, delete_file: c_int) -> c_int,
    pub stat: extern "C" fn(id: *const c_char, out: *mut PrismDlStat) -> c_int,
}

struct HttpEntry {
    req: Option<DownloadRequest>,
    media_req: Option<MediaRequest>,
    handle: Option<DownloadHandle>,
    resume: Option<ResumeState>,
    last_state: c_int,
    last_total: i64,
    last_done: i64,
    last_name: String,
    last_path: String,
    last_err: String,
}

struct TorEntry {
    info_hash: Arc<Mutex<Option<String>>>,
    out_dir: PathBuf,
    only_file: Option<usize>,
    last_state: c_int,
    last_total: i64,
    last_done: i64,
    last_name: String,
    last_path: String,
    last_err: Arc<Mutex<Option<String>>>,
}

enum TaskKind {
    Http(HttpEntry),
    Torrent(TorEntry),
}

struct Manager {
    rt: Arc<Runtime>,
    engine: Engine,
    torrent: Arc<Mutex<Option<Arc<TorrentEngine>>>>,
    storage_dir: PathBuf,
    default_conns: u8,
    tasks: HashMap<String, TaskKind>,
}

static MGR: OnceLock<Mutex<Option<Manager>>> = OnceLock::new();
static VER_C: &[u8] = b"prism-engine+torrent 1.4.4\0";

fn mgr_slot() -> &'static Mutex<Option<Manager>> {
    MGR.get_or_init(|| Mutex::new(None))
}

fn cstr_to_string(p: *const c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    let s = unsafe { CStr::from_ptr(p) };
    s.to_str().ok().map(|v| v.to_owned())
}

fn copy_cstr<const N: usize>(dst: &mut [c_char; N], s: &str) {
    dst.fill(0);
    let bytes = s.as_bytes();
    let len = bytes.len().min(N.saturating_sub(1));
    for i in 0..len {
        dst[i] = bytes[i] as c_char;
    }
}

fn resume_path(storage_dir: &PathBuf, id: &str) -> PathBuf {
    storage_dir.join(format!("{id}.resume.json"))
}

fn save_resume(storage_dir: &PathBuf, id: &str, rs: &ResumeState) {
    if let Ok(json) = serde_json::to_vec(rs) {
        let _ = fs::write(resume_path(storage_dir, id), json);
    }
}

fn load_resume(storage_dir: &PathBuf, id: &str) -> Option<ResumeState> {
    let data = fs::read(resume_path(storage_dir, id)).ok()?;
    serde_json::from_slice(&data).ok()
}

fn delete_resume(storage_dir: &PathBuf, id: &str) {
    let _ = fs::remove_file(resume_path(storage_dir, id));
}

fn map_state(s: DownloadState) -> c_int {
    match s {
        DownloadState::Probing => ST_WAIT,
        DownloadState::Downloading | DownloadState::Finalizing | DownloadState::Merging => {
            ST_RUNNING
        }
        DownloadState::Paused => ST_PAUSED,
        DownloadState::Completed => ST_DONE,
        DownloadState::Failed | DownloadState::Cancelled => ST_ERROR,
    }
}

fn map_tor_state(s: TorrentState, finished: bool) -> c_int {
    if finished {
        return ST_DONE;
    }
    match s {
        TorrentState::Initializing => ST_WAIT,
        TorrentState::Downloading => ST_RUNNING,
        TorrentState::Seeding => ST_DONE,
        TorrentState::Paused => ST_PAUSED,
        TorrentState::Error => ST_ERROR,
    }
}

fn is_torrent_url(u: &str) -> bool {
    let ul = u.to_ascii_lowercase();
    if ul.starts_with("magnet:") || ul.starts_with("p2p://") {
        return true;
    }
    let path = ul.split(['?', '#']).next().unwrap_or(&ul);
    path.ends_with(".torrent") || ul.contains(".torrent?") || ul.contains(".torrent&")
}

fn is_media_url(u: &str) -> bool {
    let ul = u.to_ascii_lowercase();
    let path = ul.split(['?', '#']).next().unwrap_or(&ul);
    path.ends_with(".m3u8")
        || path.ends_with(".m3u")
        || path.ends_with(".mpd")
        || ul.contains(".m3u8?")
        || ul.contains(".m3u8&")
        || ul.contains("/hls/")
}

/// Converts `p2p://<infohash>/<fileIdx>?tr=...` into `(magnet_url, optional_file_index)`.
fn normalize_torrent_url(u: &str) -> (String, Option<usize>) {
    if u.len() >= 6 && u[..6].eq_ignore_ascii_case("p2p://") {
        let rest = &u[6..];
        let (path_part, query_part) = match rest.find('?') {
            Some(qi) => (&rest[..qi], Some(&rest[qi + 1..])),
            None => (rest, None),
        };
        let (hash, idx_opt) = match path_part.find('/') {
            Some(si) => {
                let h = &path_part[..si];
                let idx = path_part[si + 1..].parse::<usize>().ok();
                (h, idx)
            }
            None => (path_part, None),
        };
        let mut mag = format!("magnet:?xt=urn:btih:{hash}");
        if let Some(q) = query_part {
            if !q.is_empty() {
                mag.push('&');
                mag.push_str(q);
            }
        }
        if !mag.contains("tr=") {
            for tr in [
                "udp%3A%2F%2Ftracker.opentrackr.org%3A1337%2Fannounce",
                "udp%3A%2F%2Fopen.stealth.si%3A80%2Fannounce",
                "udp%3A%2F%2Ftracker.torrent.eu.org%3A451%2Fannounce",
                "udp%3A%2F%2Fexplodie.org%3A6969%2Fannounce",
                "udp%3A%2F%2Ftracker.bittor.pw%3A1337%2Fannounce",
            ] {
                mag.push_str("&tr=");
                mag.push_str(tr);
            }
        }
        return (mag, idx_opt);
    }
    (u.to_string(), None)
}

fn make_engine(conns: u8) -> Engine {
    let mut cfg = EngineConfig::default();
    cfg.user_agent = "StremioOrigin/2.0 (Battleworld; PrismEngine)".to_string();
    cfg.default_connections = conns.clamp(1, 32);
    cfg.initial_connections = conns.min(4).max(1);
    cfg.max_connections_cap = 32;
    cfg.temp_suffix = ".prismpart".to_string();
    Engine::new(cfg)
}

fn ensure_torrent_engine(
    rt: &Arc<Runtime>,
    slot: &Arc<Mutex<Option<Arc<TorrentEngine>>>>,
    storage_dir: &PathBuf,
    default_out: &PathBuf,
) -> Result<Arc<TorrentEngine>, String> {
    {
        let g = slot.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(te) = g.as_ref() {
            return Ok(te.clone());
        }
    }
    let state_dir = storage_dir.join("torrents");
    let te = rt
        .block_on(TorrentEngine::start(
            &state_dir,
            default_out.clone(),
            &|_| true,
            None,
            0,
        ))
        .map_err(|e| format!("Failed to start Prism torrent engine: {e:#}"))?;
    let arc = Arc::new(te);
    let mut g = slot.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(existing) = g.as_ref() {
        return Ok(existing.clone());
    }
    *g = Some(arc.clone());
    Ok(arc)
}

extern "C" fn api_fn() -> c_int {
    API_VERSION
}

extern "C" fn version_fn() -> *const c_char {
    VER_C.as_ptr() as *const c_char
}

extern "C" fn start_fn(storage_dir: *const c_char, connections: c_int) -> c_int {
    let conns = connections.clamp(1, 32) as u8;
    let dir = cstr_to_string(storage_dir)
        .filter(|s| !s.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("."));
    let _ = fs::create_dir_all(&dir);

    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    if let Some(m) = guard.as_mut() {
        m.default_conns = conns;
        m.storage_dir = dir;
        return 0;
    }

    let rt = match tokio::runtime::Builder::new_multi_thread()
        .worker_threads(4)
        .enable_all()
        .build()
    {
        Ok(r) => Arc::new(r),
        Err(_) => return -1,
    };
    let engine = make_engine(conns);
    *guard = Some(Manager {
        rt,
        engine,
        torrent: Arc::new(Mutex::new(None)),
        storage_dir: dir,
        default_conns: conns,
        tasks: HashMap::new(),
    });
    0
}

extern "C" fn add_fn(
    url: *const c_char,
    dir: *const c_char,
    name: *const c_char,
    headers: *const c_char,
    id_out: *mut c_char,
    id_cap: c_int,
) -> c_int {
    let url_s = match cstr_to_string(url) {
        Some(s) if !s.is_empty() => s,
        _ => return -1,
    };
    let dir_s = cstr_to_string(dir).unwrap_or_else(|| ".".to_string());
    let name_opt = cstr_to_string(name).filter(|s| !s.is_empty());

    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    let m = match guard.as_mut() {
        Some(m) => m,
        None => return -3,
    };

    let id = Uuid::new_v4().simple().to_string();

    if is_torrent_url(&url_s) {
        let (src_url, only_file) = normalize_torrent_url(&url_s);
        let out_dir = PathBuf::from(&dir_s);
        let _ = fs::create_dir_all(&out_dir);
        let rt = m.rt.clone();
        let tor_slot = m.torrent.clone();
        let storage_dir = m.storage_dir.clone();
        let ih_slot: Arc<Mutex<Option<String>>> = Arc::new(Mutex::new(None));
        let err_slot: Arc<Mutex<Option<String>>> = Arc::new(Mutex::new(None));

        let ih_bg = ih_slot.clone();
        let err_bg = err_slot.clone();
        let out_bg = out_dir.clone();
        let src_bg = src_url.clone();
        let only_bg = only_file.map(|i| vec![i]);
        let rt_bg = rt.clone();

        // Spawn torrent session start + metadata resolution asynchronously so UI never blocks
        std::thread::spawn(move || {
            let te = match ensure_torrent_engine(&rt_bg, &tor_slot, &storage_dir, &out_bg) {
                Ok(t) => t,
                Err(e) => {
                    *err_bg.lock().unwrap_or_else(|x| x.into_inner()) = Some(e);
                    return;
                }
            };
            let source = TorrentSource::Url(src_bg);
            match rt_bg.block_on(te.add(&source, &out_bg, only_bg, false)) {
                Ok(hash) => {
                    *ih_bg.lock().unwrap_or_else(|x| x.into_inner()) = Some(hash);
                }
                Err(e) => {
                    *err_bg.lock().unwrap_or_else(|x| x.into_inner()) =
                        Some(format!("Torrent failed: {e:#}"));
                }
            }
        });

        let init_name = name_opt.unwrap_or_default();
        m.tasks.insert(
            id.clone(),
            TaskKind::Torrent(TorEntry {
                info_hash: ih_slot,
                out_dir,
                only_file,
                last_state: ST_WAIT,
                last_total: 0,
                last_done: 0,
                last_name: init_name,
                last_path: String::new(),
                last_err: err_slot,
            }),
        );
    } else if is_media_url(&url_s) {
        let parsed_url = match Url::parse(&url_s) {
            Ok(u) => u,
            Err(_) => return -2,
        };
        let mut mreq = MediaRequest::new(parsed_url, &dir_s);
        mreq.kind = MediaKind::Auto;
        mreq.variant = VariantSelection::Best;
        mreq.connections = m.default_conns;
        mreq.remux = true;
        mreq.destination = Destination {
            dir: PathBuf::from(&dir_s),
            file_name: name_opt.clone(),
            conflict: ConflictPolicy::Overwrite,
        };
        if let Some(hdrs) = cstr_to_string(headers) {
            for line in hdrs.lines() {
                if let Some((k, v)) = line.split_once(':') {
                    let k = k.trim();
                    let v = v.trim();
                    if !k.is_empty() {
                        mreq.headers.push((k.to_string(), v.to_string()));
                    }
                }
            }
        }
        let engine = m.engine.clone();
        let mreq_clone = mreq.clone();
        let handle = {
            let _entered = m.rt.enter();
            engine.start_media(mreq_clone, None, vec![])
        };
        let init_name = name_opt.unwrap_or_default();
        let init_path = if !init_name.is_empty() {
            PathBuf::from(&dir_s)
                .join(&init_name)
                .to_string_lossy()
                .into_owned()
        } else {
            String::new()
        };
        m.tasks.insert(
            id.clone(),
            TaskKind::Http(HttpEntry {
                req: None,
                media_req: Some(mreq),
                handle: Some(handle),
                resume: None,
                last_state: ST_WAIT,
                last_total: 0,
                last_done: 0,
                last_name: init_name,
                last_path: init_path,
                last_err: String::new(),
            }),
        );
    } else {
        let parsed_url = match Url::parse(&url_s) {
            Ok(u) => u,
            Err(_) => return -2,
        };
        let mut req = DownloadRequest::new(parsed_url, &dir_s);
        req.connections = m.default_conns;
        req.destination = Destination {
            dir: PathBuf::from(&dir_s),
            file_name: name_opt.clone(),
            conflict: ConflictPolicy::Overwrite,
        };

        if let Some(hdrs) = cstr_to_string(headers) {
            for line in hdrs.lines() {
                if let Some((k, v)) = line.split_once(':') {
                    let k = k.trim();
                    let v = v.trim();
                    if !k.is_empty() {
                        req.headers.push((k.to_string(), v.to_string()));
                    }
                }
            }
        }

        let engine = m.engine.clone();
        let req_clone = req.clone();
        let handle = {
            let _entered = m.rt.enter();
            engine.start(req_clone, None, vec![])
        };

        let init_name = name_opt.unwrap_or_default();
        let init_path = if !init_name.is_empty() {
            PathBuf::from(&dir_s)
                .join(&init_name)
                .to_string_lossy()
                .into_owned()
        } else {
            String::new()
        };

        m.tasks.insert(
            id.clone(),
            TaskKind::Http(HttpEntry {
                req: Some(req),
                media_req: None,
                handle: Some(handle),
                resume: None,
                last_state: ST_WAIT,
                last_total: 0,
                last_done: 0,
                last_name: init_name,
                last_path: init_path,
                last_err: String::new(),
            }),
        );
    }

    if !id_out.is_null() && id_cap > 0 {
        let bytes = id.as_bytes();
        let n = bytes.len().min((id_cap - 1) as usize);
        unsafe {
            for i in 0..n {
                *id_out.add(i) = bytes[i] as c_char;
            }
            *id_out.add(n) = 0;
        }
    }
    0
}

extern "C" fn pause_fn(id: *const c_char) -> c_int {
    let id_s = match cstr_to_string(id) {
        Some(s) if !s.is_empty() => s,
        _ => return -1,
    };
    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    let m = match guard.as_mut() {
        Some(m) => m,
        None => return -1,
    };
    let storage = m.storage_dir.clone();
    let rt = m.rt.clone();
    let tor = m.torrent.lock().unwrap_or_else(|e| e.into_inner()).clone();
    let entry = match m.tasks.get_mut(&id_s) {
        Some(e) => e,
        None => return -1,
    };

    match entry {
        TaskKind::Http(he) => {
            if let Some(h) = he.handle.take() {
                let snap = h.snapshot();
                he.last_done = snap.downloaded as i64;
                if let Some(t) = snap.total {
                    he.last_total = t as i64;
                }
                if let Some(n) = snap.file_name {
                    he.last_name = n;
                }
                if let Some(p) = snap.path {
                    he.last_path = p.to_string_lossy().into_owned();
                }
                if let Some(rs) = rt.block_on(h.pause()) {
                    save_resume(&storage, &id_s, &rs);
                    he.resume = Some(rs);
                }
            }
            he.last_state = ST_PAUSED;
        }
        TaskKind::Torrent(te_entry) => {
            if let (Some(te), Some(hash)) = (
                tor,
                te_entry
                    .info_hash
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .clone(),
            ) {
                let _ = rt.block_on(te.pause(&hash));
            }
            te_entry.last_state = ST_PAUSED;
        }
    }
    0
}

extern "C" fn resume_fn(id: *const c_char) -> c_int {
    let id_s = match cstr_to_string(id) {
        Some(s) if !s.is_empty() => s,
        _ => return -1,
    };
    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    let m = match guard.as_mut() {
        Some(m) => m,
        None => return -1,
    };
    let storage = m.storage_dir.clone();
    let engine = m.engine.clone();
    let rt = m.rt.clone();
    let conns = m.default_conns;
    let tor = m.torrent.lock().unwrap_or_else(|e| e.into_inner()).clone();
    let entry = match m.tasks.get_mut(&id_s) {
        Some(e) => e,
        None => return -1,
    };

    match entry {
        TaskKind::Http(he) => {
            if he.handle.is_some() && he.last_state == ST_RUNNING {
                return 0;
            }
            let rs = he.resume.clone().or_else(|| load_resume(&storage, &id_s));
            let handle = if let Some(mut mreq) = he.media_req.clone() {
                mreq.connections = conns;
                let _entered = rt.enter();
                engine.start_media(mreq, rs, vec![])
            } else if let Some(mut req) = he.req.clone() {
                req.connections = conns;
                let _entered = rt.enter();
                engine.start(req, rs, vec![])
            } else {
                return -1;
            };
            he.handle = Some(handle);
            he.last_state = ST_RUNNING;
            he.last_err.clear();
        }
        TaskKind::Torrent(te_entry) => {
            if let (Some(te), Some(hash)) = (
                tor,
                te_entry
                    .info_hash
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .clone(),
            ) {
                let _ = rt.block_on(te.resume(&hash));
            }
            te_entry.last_state = ST_RUNNING;
            *te_entry.last_err.lock().unwrap_or_else(|e| e.into_inner()) = None;
        }
    }
    0
}

extern "C" fn remove_fn(id: *const c_char, delete_file: c_int) -> c_int {
    let id_s = match cstr_to_string(id) {
        Some(s) if !s.is_empty() => s,
        _ => return -1,
    };
    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    let m = match guard.as_mut() {
        Some(m) => m,
        None => return -1,
    };
    let storage = m.storage_dir.clone();
    let rt = m.rt.clone();
    let tor = m.torrent.lock().unwrap_or_else(|e| e.into_inner()).clone();
    if let Some(entry) = m.tasks.remove(&id_s) {
        match entry {
            TaskKind::Http(mut he) => {
                if let Some(h) = he.handle.take() {
                    h.cancel(delete_file != 0);
                }
                if delete_file != 0 && !he.last_path.is_empty() {
                    let _ = fs::remove_file(&he.last_path);
                    let _ = fs::remove_file(format!("{}.prismpart", he.last_path));
                }
                delete_resume(&storage, &id_s);
            }
            TaskKind::Torrent(te_entry) => {
                if let (Some(te), Some(hash)) = (
                    tor,
                    te_entry
                        .info_hash
                        .lock()
                        .unwrap_or_else(|e| e.into_inner())
                        .clone(),
                ) {
                    let _ = rt.block_on(te.remove(&hash, delete_file != 0));
                }
            }
        }
        return 0;
    }
    delete_resume(&storage, &id_s);
    -1
}

extern "C" fn stat_fn(id: *const c_char, out: *mut PrismDlStat) -> c_int {
    if out.is_null() {
        return -1;
    }
    let id_s = match cstr_to_string(id) {
        Some(s) if !s.is_empty() => s,
        _ => return -1,
    };
    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    let m = match guard.as_mut() {
        Some(m) => m,
        None => return -1,
    };
    let storage = m.storage_dir.clone();
    let rt = m.rt.clone();
    let tor = m.torrent.lock().unwrap_or_else(|e| e.into_inner()).clone();
    let entry = match m.tasks.get_mut(&id_s) {
        Some(e) => e,
        None => {
            unsafe {
                (*out).state = ST_GONE;
            }
            return -1;
        }
    };

    let mut st = PrismDlStat {
        state: ST_WAIT,
        total: 0,
        done: 0,
        speed: 0,
        connections: 0,
        name: [0; 256],
        path: [0; 1024],
        err: [0; 200],
    };

    match entry {
        TaskKind::Http(he) => {
            st.state = he.last_state;
            st.total = he.last_total;
            st.done = he.last_done;
            if let Some(h) = he.handle.as_ref() {
                let snap = h.snapshot();
                st.state = map_state(snap.state);
                st.done = snap.downloaded as i64;
                st.total = snap.total.map(|t| t as i64).unwrap_or(he.last_total);
                st.speed = snap.speed as i64;
                st.connections = snap.active_connections as c_int;
                if let Some(n) = snap.file_name {
                    he.last_name = n;
                }
                if let Some(p) = snap.path {
                    he.last_path = p.to_string_lossy().into_owned();
                }
                he.last_state = st.state;
                he.last_done = st.done;
                he.last_total = st.total;

                if st.state == ST_ERROR && he.last_err.is_empty() {
                    if let Some(h_done) = he.handle.take() {
                        if let Err(e) = rt.block_on(h_done.wait()) {
                            he.last_err = e.to_string();
                        }
                    }
                } else if st.state == ST_DONE {
                    delete_resume(&storage, &id_s);
                }
            }
            copy_cstr(&mut st.name, &he.last_name);
            copy_cstr(&mut st.path, &he.last_path);
            copy_cstr(&mut st.err, &he.last_err);
        }
        TaskKind::Torrent(te_entry) => {
            st.state = te_entry.last_state;
            st.total = te_entry.last_total;
            st.done = te_entry.last_done;
            if let Some(err_s) = te_entry
                .last_err
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .clone()
            {
                st.state = ST_ERROR;
                te_entry.last_state = ST_ERROR;
                copy_cstr(&mut st.err, &err_s);
            } else if let (Some(te), Some(hash)) = (
                tor,
                te_entry
                    .info_hash
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .clone(),
            ) {
                if let Some(p) = te.progress(&hash) {
                    st.state = map_tor_state(p.state, p.finished);
                    st.done = p.downloaded as i64;
                    st.total = p.total as i64;
                    st.speed = p.download_speed as i64;
                    st.connections = p.peers as c_int;
                    te_entry.last_state = st.state;
                    te_entry.last_done = st.done;
                    te_entry.last_total = st.total;
                    if let Some(nm) = p.name {
                        te_entry.last_name = nm;
                    }
                    if let Some(e) = p.error {
                        copy_cstr(&mut st.err, &e);
                    }
                }
                if te_entry.last_path.is_empty() {
                    if let Some(meta) = te.meta(&hash) {
                        if let Some(idx) = te_entry.only_file {
                            if let Some(f) = meta.files.iter().find(|f| f.index == idx) {
                                let base = if meta.files.len() > 1 {
                                    te_entry.out_dir.join(&meta.name)
                                } else {
                                    te_entry.out_dir.clone()
                                };
                                te_entry.last_path =
                                    base.join(&f.path).to_string_lossy().into_owned();
                            }
                        } else if let Some(f) = meta.files.first() {
                            let base = if meta.files.len() > 1 {
                                te_entry.out_dir.join(&meta.name)
                            } else {
                                te_entry.out_dir.clone()
                            };
                            te_entry.last_path =
                                base.join(&f.path).to_string_lossy().into_owned();
                        }
                    }
                }
            }
            copy_cstr(&mut st.name, &te_entry.last_name);
            copy_cstr(&mut st.path, &te_entry.last_path);
        }
    }

    unsafe {
        *out = st;
    }
    0
}

static API_TABLE: PrismDlApi = PrismDlApi {
    api: api_fn,
    version: version_fn,
    start: start_fn,
    add: add_fn,
    pause: pause_fn,
    resume: resume_fn,
    remove: remove_fn,
    stat: stat_fn,
};

#[unsafe(no_mangle)]
pub extern "C" fn prismdl_get() -> *const PrismDlApi {
    &API_TABLE
}
