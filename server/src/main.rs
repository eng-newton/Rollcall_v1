use axum::{
    extract::{Path, Query, State},
    http::StatusCode,
    routing::{get, post},
    Json, Router,
};
use chrono::{NaiveDateTime, Utc};
use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use std::{
    net::SocketAddr,
    sync::{Arc, Mutex},
};
use tower_http::cors::{Any, CorsLayer};

#[derive(Clone)]
struct AppState {
    db: Arc<Mutex<Connection>>,
}

#[derive(Deserialize)]
struct BatchPayload {
    device_id: String,
    records: Vec<ScanRecord>,
}

#[derive(Deserialize)]
struct ScanRecord {
    uuid: String,
    card_uid: String,
    #[serde(default)]
    member_code: String,
    #[serde(default)]
    role: String,
    direction: String,
    timestamp: String,
}

#[derive(Serialize)]
struct BatchResponse {
    acknowledged: Vec<String>,
    rejected_unknown: Vec<String>,
}

#[derive(Deserialize)]
struct EnrollRequest {
    id: String,
    role: String,
    name: String,
    tag: String,
    group_name: String,
}

#[derive(Deserialize)]
struct TapRequest {
    tag: String,
    direction: String,
    timestamp: Option<String>,
}

#[derive(Serialize)]
struct MemberRow {
    id: String,
    role: String,
    name: String,
    tag: String,
    group_name: String,
    status: String,
    arrived: Option<String>,
    left: Option<String>,
    total_hours: f64,
}

#[derive(Serialize)]
struct BlockedRow {
    uuid: String,
    device_id: String,
    card_uid: String,
    reason: String,
    timestamp: String,
}

#[derive(Deserialize)]
struct MemberQuery {
    role: Option<String>,
    q: Option<String>,
}

#[tokio::main]
async fn main() {
    let conn = Connection::open("rollcall.db").expect("failed to open rollcall.db");
    init_db(&conn);

    let state = AppState {
        db: Arc::new(Mutex::new(conn)),
    };

    let cors = CorsLayer::new()
        .allow_origin(Any)
        .allow_methods(Any)
        .allow_headers(Any);

    let app = Router::new()
        .route("/health", get(|| async { "ok" }))
        .route("/api/v1/rollcall/batch", post(ingest_batch))
        .route("/api/v1/rollcall/tap", post(record_tap))
        .route("/api/v1/rollcall/members", get(list_members).post(enroll_member))
        .route("/api/v1/rollcall/members/{id}/summary", get(member_summary))
        .route("/api/v1/rollcall/blocked", get(list_blocked))
        .layer(cors)
        .with_state(state);

    let addr = SocketAddr::from(([0, 0, 0, 0], 3000));
    println!("Rollcall_v1 server listening on http://{addr}");
    let listener = tokio::net::TcpListener::bind(addr).await.unwrap();
    axum::serve(listener, app).await.unwrap();
}

fn init_db(conn: &Connection) {
    conn.execute_batch(
        "
        CREATE TABLE IF NOT EXISTS members (
            id TEXT PRIMARY KEY,
            role TEXT NOT NULL,
            name TEXT NOT NULL,
            tag TEXT NOT NULL UNIQUE,
            group_name TEXT NOT NULL,
            active INTEGER NOT NULL DEFAULT 1
        );

        CREATE TABLE IF NOT EXISTS attendance_logs (
            uuid TEXT PRIMARY KEY,
            device_id TEXT NOT NULL,
            member_id TEXT NOT NULL,
            card_uid TEXT NOT NULL,
            direction TEXT NOT NULL,
            timestamp TEXT NOT NULL
        );

        CREATE TABLE IF NOT EXISTS blocked_logs (
            uuid TEXT PRIMARY KEY,
            device_id TEXT NOT NULL,
            card_uid TEXT NOT NULL,
            reason TEXT NOT NULL,
            timestamp TEXT NOT NULL
        );

        INSERT OR IGNORE INTO members (id, role, name, tag, group_name)
        VALUES
            ('ADM-2026-014', 'student', 'Brian Otieno', 'RF-1001', 'Mechatronics L6'),
            ('ADM-2026-019', 'student', 'Amina Hassan', 'RF-1002', 'Mechatronics L6'),
            ('STF-051', 'teacher', 'Eng. Kariuki', 'TCH-501', 'PLC & Automation');
        ",
    )
    .expect("failed to init db");
}

fn normalize_ts(raw: Option<String>) -> String {
    match raw {
        Some(s) if !s.trim().is_empty() => s.replace('T', " ").chars().take(19).collect(),
        _ => Utc::now().format("%Y-%m-%d %H:%M:%S").to_string(),
    }
}

async fn ingest_batch(
    State(state): State<AppState>,
    Json(payload): Json<BatchPayload>,
) -> Result<Json<BatchResponse>, StatusCode> {
    let mut conn = state.db.lock().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
    let tx = conn.transaction().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;

    let mut acknowledged = Vec::new();
    let mut rejected_unknown = Vec::new();

    for rec in payload.records {
        let uid = rec.card_uid.trim().to_uppercase();
        let ts = normalize_ts(Some(rec.timestamp));
        let member_id: Option<String> = tx
            .query_row(
                "SELECT id FROM members WHERE UPPER(tag) = ?1 AND active = 1",
                params![uid],
                |row| row.get(0),
            )
            .ok();

        match member_id {
            Some(mid) => {
                tx.execute(
                    "INSERT OR IGNORE INTO attendance_logs (uuid, device_id, member_id, card_uid, direction, timestamp)
                     VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
                    params![rec.uuid, payload.device_id, mid, uid, rec.direction, ts],
                )
                .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
                acknowledged.push(rec.uuid);
            }
            None => {
                tx.execute(
                    "INSERT OR IGNORE INTO blocked_logs (uuid, device_id, card_uid, reason, timestamp)
                     VALUES (?1, ?2, ?3, 'UNREGISTERED_RFID', ?4)",
                    params![rec.uuid, payload.device_id, uid, ts],
                )
                .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
                rejected_unknown.push(rec.uuid);
            }
        }
    }

    tx.commit().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
    Ok(Json(BatchResponse {
        acknowledged,
        rejected_unknown,
    }))
}

async fn record_tap(
    State(state): State<AppState>,
    Json(req): Json<TapRequest>,
) -> Result<(StatusCode, Json<serde_json::Value>), StatusCode> {
    let conn = state.db.lock().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
    let tag = req.tag.trim().to_uppercase();
    let dir = if req.direction.trim().eq_ignore_ascii_case("OUT") { "OUT" } else { "IN" };
    let ts = normalize_ts(req.timestamp);
    let uuid = format!("web-{}", Utc::now().timestamp_nanos_opt().unwrap_or(0));

    let member: Option<(String, String)> = conn
        .query_row(
            "SELECT id, name FROM members WHERE UPPER(tag) = ?1 AND active = 1",
            params![tag],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )
        .ok();

    match member {
        Some((mid, name)) => {
            conn.execute(
                "INSERT INTO attendance_logs (uuid, device_id, member_id, card_uid, direction, timestamp)
                 VALUES (?1, 'WEB-GATE', ?2, ?3, ?4, ?5)",
                params![uuid, mid, tag, dir, ts],
            )
            .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
            Ok((
                StatusCode::OK,
                Json(serde_json::json!({ "allowed": true, "member_id": mid, "name": name, "direction": dir, "timestamp": ts })),
            ))
        }
        None => {
            conn.execute(
                "INSERT INTO blocked_logs (uuid, device_id, card_uid, reason, timestamp)
                 VALUES (?1, 'WEB-GATE', ?2, 'UNREGISTERED_RFID', ?3)",
                params![uuid, tag, ts],
            )
            .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
            Ok((
                StatusCode::FORBIDDEN,
                Json(serde_json::json!({ "allowed": false, "tag": tag, "reason": "UNREGISTERED_RFID" })),
            ))
        }
    }
}

async fn enroll_member(
    State(state): State<AppState>,
    Json(req): Json<EnrollRequest>,
) -> Result<(StatusCode, &'static str), (StatusCode, String)> {
    let conn = state.db.lock().map_err(|_| (StatusCode::INTERNAL_SERVER_ERROR, "db lock".into()))?;
    let role = req.role.trim().to_lowercase();
    if role != "student" && role != "teacher" {
        return Err((StatusCode::BAD_REQUEST, "role must be student or teacher".into()));
    }

    conn.execute(
        "INSERT INTO members (id, role, name, tag, group_name, active) VALUES (?1, ?2, ?3, ?4, ?5, 1)",
        params![
            req.id.trim().to_uppercase(),
            role,
            req.name.trim(),
            req.tag.trim().to_uppercase(),
            req.group_name.trim(),
        ],
    )
    .map_err(|e| (StatusCode::CONFLICT, format!("duplicate id or tag: {e}")))?;

    Ok((StatusCode::CREATED, "enrolled"))
}

fn compute_summary(conn: &Connection, member_id: &str) -> (String, Option<String>, Option<String>, f64) {
    let mut stmt = conn
        .prepare("SELECT direction, timestamp FROM attendance_logs WHERE member_id = ?1 ORDER BY timestamp ASC")
        .unwrap();
    let rows: Vec<(String, String)> = stmt
        .query_map(params![member_id], |r| Ok((r.get(0)?, r.get(1)?)))
        .unwrap()
        .filter_map(Result::ok)
        .collect();

    let mut arrived = None;
    let mut last_out = None;
    let mut status = "OUT".to_string();
    let mut open_in: Option<NaiveDateTime> = None;
    let mut total_secs: i64 = 0;

    for (dir, ts) in rows {
        let parsed = NaiveDateTime::parse_from_str(&ts, "%Y-%m-%d %H:%M:%S").ok();
        if dir == "IN" {
            if arrived.is_none() {
                arrived = Some(ts.clone());
            }
            status = "IN".to_string();
            open_in = parsed;
        } else if dir == "OUT" {
            last_out = Some(ts.clone());
            status = "OUT".to_string();
            if let (Some(in_t), Some(out_t)) = (open_in.take(), parsed) {
                if out_t > in_t {
                    total_secs += (out_t - in_t).num_seconds();
                }
            }
        }
    }

    if status == "IN" {
        if let Some(in_t) = open_in {
            let now = Utc::now().naive_utc();
            if now > in_t {
                total_secs += (now - in_t).num_seconds();
            }
        }
    }

    let left = if status == "OUT" { last_out } else { None };
    let hours = ((total_secs as f64) / 3600.0 * 10.0).round() / 10.0;
    (status, arrived, left, hours)
}

async fn list_members(
    State(state): State<AppState>,
    Query(q): Query<MemberQuery>,
) -> Result<Json<Vec<MemberRow>>, StatusCode> {
    let conn = state.db.lock().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
    let mut stmt = conn
        .prepare("SELECT id, role, name, tag, group_name FROM members WHERE active = 1 ORDER BY name ASC")
        .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;

    let rows: Vec<(String, String, String, String, String)> = stmt
        .query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)))
        .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?
        .filter_map(Result::ok)
        .collect();

    let role_f = q.role.as_deref().map(str::to_lowercase);
    let q_f = q.q.as_deref().map(str::to_lowercase);

    let mut out = Vec::new();
    for (id, role, name, tag, group_name) in rows {
        if let Some(ref rf) = role_f {
            if &role.to_lowercase() != rf {
                continue;
            }
        }
        if let Some(ref sf) = q_f {
            let hay = format!("{id} {name} {tag} {group_name}").to_lowercase();
            if !hay.contains(sf) {
                continue;
            }
        }
        let (status, arrived, left, total_hours) = compute_summary(&conn, &id);
        out.push(MemberRow { id, role, name, tag, group_name, status, arrived, left, total_hours });
    }
    Ok(Json(out))
}

async fn member_summary(
    State(state): State<AppState>,
    Path(id): Path<String>,
) -> Result<Json<MemberRow>, StatusCode> {
    let conn = state.db.lock().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
    let row: Result<(String, String, String, String, String), _> = conn.query_row(
        "SELECT id, role, name, tag, group_name FROM members WHERE UPPER(id) = UPPER(?1)",
        params![id],
        |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)),
    );

    let (mid, role, name, tag, group_name) = match row {
        Ok(v) => v,
        Err(_) => return Err(StatusCode::NOT_FOUND),
    };

    let (status, arrived, left, total_hours) = compute_summary(&conn, &mid);
    Ok(Json(MemberRow { id: mid, role, name, tag, group_name, status, arrived, left, total_hours }))
}

async fn list_blocked(State(state): State<AppState>) -> Result<Json<Vec<BlockedRow>>, StatusCode> {
    let conn = state.db.lock().map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;
    let mut stmt = conn
        .prepare("SELECT uuid, device_id, card_uid, reason, timestamp FROM blocked_logs ORDER BY timestamp DESC LIMIT 100")
        .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?;

    let rows = stmt
        .query_map([], |r| {
            Ok(BlockedRow {
                uuid: r.get(0)?,
                device_id: r.get(1)?,
                card_uid: r.get(2)?,
                reason: r.get(3)?,
                timestamp: r.get(4)?,
            })
        })
        .map_err(|_| StatusCode::INTERNAL_SERVER_ERROR)?
        .filter_map(Result::ok)
        .collect();

    Ok(Json(rows))
}