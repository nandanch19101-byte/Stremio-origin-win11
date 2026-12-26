//! C ABI wrapper around `prism-engine` (MIT, FortoGraphy/prism-download-manager)
//! for dynamic loading by Stremio Origin Windows 11 (`libprismdl.dll`).

use std::collections::HashMap;
use std::ffi::{CStr, c_char, c_int};
use std::fs;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, OnceLock};

use prism_engine::{
    ConflictPolicy, Destination, DownloadHandle, DownloadRequest, DownloadState, Engine,
    EngineConfig, ResumeState, Url,
};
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

struct TaskEntry {
    req: DownloadRequest,
    handle: Option<DownloadHandle>,
    resume: Option<ResumeState>,
    last_state: c_int,
    last_total: i64,
    last_done: i64,
    last_name: String,
    last_path: String,
    last_err: String,
}

struct Manager {
    rt: Runtime,
    engine: Engine,
    storage_dir: PathBuf,
    default_conns: u8,
    tasks: HashMap<String, TaskEntry>,
}

static MGR: OnceLock<Mutex<Option<Manager>>> = OnceLock::new();
static VER_C: &[u8] = b"prism-engine 1.4.4\0";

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

fn make_engine(conns: u8) -> Engine {
    let mut cfg = EngineConfig::default();
    cfg.user_agent = "StremioOrigin/2.0 (Battleworld; PrismEngine)".to_string();
    cfg.default_connections = conns.clamp(1, 32);
    cfg.initial_connections = conns.min(4).max(1);
    cfg.max_connections_cap = 32;
    cfg.temp_suffix = ".prismpart".to_string();
    Engine::new(cfg)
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
        Ok(r) => r,
        Err(_) => return -1,
    };
    let engine = make_engine(conns);
    *guard = Some(Manager {
        rt,
        engine,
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
    let parsed_url = match Url::parse(&url_s) {
        Ok(u) => u,
        Err(_) => return -2,
    };
    let dir_s = cstr_to_string(dir).unwrap_or_else(|| ".".to_string());
    let name_opt = cstr_to_string(name).filter(|s| !s.is_empty());

    let mut guard = mgr_slot().lock().unwrap_or_else(|e| e.into_inner());
    let m = match guard.as_mut() {
        Some(m) => m,
        None => return -3,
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

    let id = Uuid::new_v4().simple().to_string();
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
        TaskEntry {
            req,
            handle: Some(handle),
            resume: None,
            last_state: ST_WAIT,
            last_total: 0,
            last_done: 0,
            last_name: init_name,
            last_path: init_path,
            last_err: String::new(),
        },
    );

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
    let entry = match m.tasks.get_mut(&id_s) {
        Some(e) => e,
        None => return -1,
    };

    if let Some(h) = entry.handle.take() {
        let snap = h.snapshot();
        entry.last_done = snap.downloaded as i64;
        if let Some(t) = snap.total {
            entry.last_total = t as i64;
        }
        if let Some(n) = snap.file_name {
            entry.last_name = n;
        }
        if let Some(p) = snap.path {
            entry.last_path = p.to_string_lossy().into_owned();
        }
        let rs_opt = m.rt.block_on(h.pause());
        if let Some(rs) = rs_opt {
            save_resume(&storage, &id_s, &rs);
            entry.resume = Some(rs);
        }
    }
    entry.last_state = ST_PAUSED;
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
    let entry = match m.tasks.get_mut(&id_s) {
        Some(e) => e,
        None => return -1,
    };
    if entry.handle.is_some() && entry.last_state == ST_RUNNING {
        return 0;
    }
    let rs = entry
        .resume
        .clone()
        .or_else(|| load_resume(&storage, &id_s));
    let mut req = entry.req.clone();
    req.connections = m.default_conns;
    let handle = {
        let _entered = m.rt.enter();
        engine.start(req, rs, vec![])
    };
    entry.handle = Some(handle);
    entry.last_state = ST_RUNNING;
    entry.last_err.clear();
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
    if let Some(mut entry) = m.tasks.remove(&id_s) {
        if let Some(h) = entry.handle.take() {
            h.cancel(delete_file != 0);
        } else if delete_file != 0 && !entry.last_path.is_empty() {
            let _ = fs::remove_file(&entry.last_path);
            let _ = fs::remove_file(format!("{}.prismpart", entry.last_path));
        }
        delete_resume(&storage, &id_s);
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
        state: entry.last_state,
        total: entry.last_total,
        done: entry.last_done,
        speed: 0,
        connections: 0,
        name: [0; 256],
        path: [0; 1024],
        err: [0; 200],
    };

    if let Some(h) = entry.handle.as_ref() {
        let snap = h.snapshot();
        st.state = map_state(snap.state);
        st.done = snap.downloaded as i64;
        st.total = snap.total.map(|t| t as i64).unwrap_or(entry.last_total);
        st.speed = snap.speed as i64;
        st.connections = snap.active_connections as c_int;
        if let Some(n) = snap.file_name {
            entry.last_name = n;
        }
        if let Some(p) = snap.path {
            entry.last_path = p.to_string_lossy().into_owned();
        }
        entry.last_state = st.state;
        entry.last_done = st.done;
        entry.last_total = st.total;

        if st.state == ST_ERROR && entry.last_err.is_empty() {
            if let Some(h_done) = entry.handle.take() {
                if let Err(e) = m.rt.block_on(h_done.wait()) {
                    entry.last_err = e.to_string();
                }
            }
        } else if st.state == ST_DONE {
            delete_resume(&storage, &id_s);
        }
    }

    copy_cstr(&mut st.name, &entry.last_name);
    copy_cstr(&mut st.path, &entry.last_path);
    copy_cstr(&mut st.err, &entry.last_err);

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
    Arc::new(0u8); // keeps std/alloc linked cleanly
    &API_TABLE
}
