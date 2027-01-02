use super::*;
use build_core::frame::{self, MessageReader};
use std::fs::File;

fn scratch(name: &str) -> PathBuf {
    crate::scratch(&format!("channel-{name}"))
}

/// A profile folder with the mods the tests change.
fn profile(name: &str) -> (PathBuf, Config) {
    let d = scratch(name);
    let prof = d.join("profile");
    std::fs::create_dir_all(&prof).unwrap();
    std::fs::write(
        prof.join("profile.json"),
        r#"{"v":1,"name":"Ann","mods":[{"id":"a","on":true,"granted":["network"]},{"id":"b","on":false}]}"#,
    )
    .unwrap();
    let cfg = Config {
        profile: prof,
        version: d.join("v"),
        cache: d.join("cache"),
        output: Output::Json,
        confirm: Arc::new(|_| false),
        builder: "test-builder".into(),
        game: None,
        restart: Default::default(),
        passed: Default::default(),
        control: None,
        switches: Vec::new(),
        any_stamp: false,
    };
    (d, cfg)
}

/// The game's side of a served channel.
struct Game {
    to: Option<File>,
    from: MessageReader<File>,
    server: Option<std::thread::JoinHandle<Served>>,
}

/// A message the game says, in its frames.
fn say(to: &mut File, msg: &str) {
    frame::write_message(to, frame::BUILDER_JSON, msg.as_bytes()).unwrap();
}

/// The builder's next message, as JSON.
fn hear(from: &mut MessageReader<File>) -> Value {
    let msg = from.next_message().unwrap().expect("the builder closed the channel");
    serde_json::from_slice(&msg).unwrap_or_else(|e| panic!("{:?}: {e}", String::from_utf8_lossy(&msg)))
}

/// The game's end closed for writing: the builder reads the end of its stream (Linux: the one socket, whose read side
/// the test holds too, shut for writing).
fn hang_up(to: File) {
    #[cfg(unix)]
    {
        let sock = std::os::unix::net::UnixStream::from(std::os::fd::OwnedFd::from(to));
        let _ = sock.shutdown(std::net::Shutdown::Write);
    }
    #[cfg(windows)]
    drop(to);
}

/// A channel served by [`serve`] on a thread: the game's ends, and the thread.
fn served(cfg: Config, stop: Arc<AtomicBool>) -> (File, MessageReader<File>, std::thread::JoinHandle<Served>) {
    let (server_end, child) = build_core::channel::open().unwrap();
    let (from, to) = child.into_files().unwrap();
    let t = std::thread::spawn(move || serve(cfg, server_end.reader, server_end.writer, &stop));
    (to, MessageReader::new(from, true), t)
}

fn hook_of(
    f: impl Fn(&Request, &BuilderCx, &dyn Fn(Event)) -> Result<Value, OpError> + Send + Sync + 'static,
) -> Arc<Hook> {
    Arc::new(f)
}

impl Game {
    fn start(cfg: Config, hook: Arc<Hook>, ops: &'static [&'static str]) -> Game {
        let (server_end, child) = build_core::channel::open().unwrap();
        let (from, to) = child.into_files().unwrap();
        let (server_in, server_out) = (server_end.reader, server_end.writer);
        let server =
            std::thread::spawn(move || serve_with(cfg, server_in, server_out, &AtomicBool::new(false), hook, ops));
        Game { to: Some(to), from: MessageReader::new(from, true), server: Some(server) }
    }

    fn plain(cfg: Config) -> Game {
        Game::start(cfg, hook_of(|_, _, _| Err(OpError::new("unknown_op", "no such op"))), &[])
    }

    fn say(&mut self, msg: &str) {
        say(self.to.as_mut().unwrap(), msg);
    }

    fn hear(&mut self) -> Value {
        hear(&mut self.from)
    }

    fn ask(&mut self, line: &str) -> Value {
        self.say(line);
        self.hear()
    }

    fn hello(&mut self) -> Value {
        self.ask(r#"{"id":1,"op":"hello","v":2,"stamp":"test-builder"}"#)
    }

    /// The game ends: its end closes; what the builder served.
    fn end(&mut self) -> Served {
        if let Some(to) = self.to.take() {
            hang_up(to);
        }
        self.server.take().unwrap().join().unwrap()
    }
}

#[test]
fn hello_answers_the_version_the_builder_and_the_ops() {
    let (d, cfg) = profile("hello");
    let mut g = Game::start(cfg, hook_of(|_, _, _| Err(OpError::new("unknown_op", "no such op"))), &["install"]);
    let r = g.hello();
    assert_eq!(r["id"], 1);
    assert_eq!(r["ok"], true);
    assert_eq!(r["result"]["v"], 2);
    assert_eq!(r["result"]["builder"], "test-builder");
    assert_eq!(
        r["result"]["ops"],
        json!([
            "hello",
            "profile",
            "set_mods",
            "restart",
            "cancel",
            "open",
            "trust",
            "perf_send",
            "save_download",
            "bug_report",
            "mods_watch",
            "net_channel",
            "reconnect",
            "settings_write",
            "message_box",
            "clip_cursor",
            "install"
        ])
    );
    // (the id is optional in hello: the reply says null)
    assert_eq!(g.ask(r#"{"op":"hello","v":2,"stamp":"test-builder"}"#)["id"], Value::Null);
    // (a version it does not speak: 1, the one before hello said the start)
    let r = g.ask(r#"{"id":2,"op":"hello","v":1,"stamp":"test-builder"}"#);
    assert_eq!((r["ok"].as_bool(), r["code"].as_str()), (Some(false), Some("refused")));
    // (the stamp of the builder that built the game: this one's is taken, another's refused)
    assert_eq!(g.ask(r#"{"id":3,"op":"hello","v":2,"stamp":"test-builder"}"#)["ok"], true);
    let r = g.ask(r#"{"id":4,"op":"hello","v":2,"stamp":"v0 other"}"#);
    assert_eq!((r["ok"].as_bool(), r["code"].as_str()), (Some(false), Some("refused")), "another builder's game");
    let r = g.ask(r#"{"id":5,"op":"hello","v":2}"#);
    assert_eq!((r["ok"].as_bool(), r["code"].as_str()), (Some(false), Some("refused")), "a game with no stamp");
    assert_eq!(g.end().requests, 6);
    assert!(!stamp_matches("", "") && !stamp_matches("", "b") && stamp_matches("b", "b"));
    std::fs::remove_dir_all(d).unwrap();
}

/// `hello` carries what the builder decided for this start (build_core::channel::Start): what the sandbox set once the
/// game started, before it said hello; nothing undecided.
#[test]
fn hello_carries_what_the_builder_decided() {
    let (d, cfg) = profile("hello-start");
    let start = cfg.passed.start.clone();
    let mut g = Game::plain(cfg);
    {
        let mut s = start.lock().unwrap();
        s.settings = Some("/p/settings/settings.toml".into());
        s.landlock = 9;
        s.private = Some((0, 0));
        s.note = vec!["sandbox: the game confined by the builder".into()];
    }
    let r = g.hello();
    assert_eq!(
        r["result"]["start"],
        json!({
            "settings": "/p/settings/settings.toml",
            "landlock": 9,
            "private": [0, 0],
            "note": ["sandbox: the game confined by the builder"],
        })
    );
    g.end();
    let (d2, plain) = profile("hello-start-none");
    let mut g = Game::plain(plain);
    assert_eq!(g.hello()["result"]["start"], json!({}), "nothing decided, nothing said");
    g.end();
    std::fs::remove_dir_all(d).unwrap();
    std::fs::remove_dir_all(d2).unwrap();
}

#[test]
fn the_first_request_is_hello_and_every_other_is_typed_and_checked() {
    let (d, cfg) = profile("forged");
    let mut g = Game::plain(cfg);
    assert_eq!(g.ask(r#"{"id":1,"op":"profile"}"#)["code"], "refused");
    g.hello();
    for (line, code) in [
        ("not json", "bad_args"),
        ("[1,2]", "bad_args"),
        ("\"x\"", "bad_args"),
        (r#"{"id":2}"#, "bad_args"),
        (r#"{"id":2,"op":7}"#, "bad_args"),
        (r#"{"op":"profile"}"#, "bad_args"),
        (r#"{"id":2,"op":"profile","args":[1]}"#, "bad_args"),
        (r#"{"id":2,"op":"fetch_url","args":{"url":"https://x"}}"#, "unknown_op"),
        (r#"{"id":2,"op":"../../etc"}"#, "unknown_op"),
        (r#"{"id":2,"op":"UPPER"}"#, "unknown_op"),
    ] {
        let r = g.ask(line);
        assert_eq!((r["ok"].as_bool(), r["code"].as_str()), (Some(false), Some(code)), "{line}: {r}");
    }
    // (an op the hook does not know is the hook's to refuse: unknown_op)
    assert_eq!(g.ask(r#"{"id":3,"op":"install","args":{}}"#)["code"], "unknown_op");
    // (still serving)
    assert_eq!(g.ask(r#"{"id":4,"op":"profile"}"#)["ok"], true);
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn the_mod_apis_hook_reads_the_games_ops() {
    let (d, cfg) = profile("stub");
    let (mut to, mut from, t) = served(cfg, Arc::default());
    say(&mut to, r#"{"id":1,"op":"hello","v":2,"stamp":"test-builder"}"#);
    say(&mut to, r#"{"id":2,"op":"install","args":{}}"#);
    hear(&mut from);
    let r = hear(&mut from);
    assert_eq!(
        (r["id"].as_u64(), r["ok"].as_bool(), r["code"].as_str()),
        (Some(2), Some(false), Some("bad_args")),
        "install without its id"
    );
    hang_up(to);
    t.join().unwrap();
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn a_message_over_the_limit_or_a_broken_frame_closes_the_channel() {
    let (d, cfg) = profile("long");
    let mut g = Game::plain(cfg);
    g.hello();
    // (a run of frames past the limit: the builder stops reading at it and may close its end before the rest is
    // written; a broken pipe here is the builder hanging up, as it should, not a failure)
    let chunk = frame::put(frame::BUILDER_JSON, frame::MORE, &[b'a'; frame::PAYLOAD_MAX]).unwrap();
    let to = g.to.as_mut().unwrap();
    for _ in 0..=LINE_MAX / frame::PAYLOAD_MAX {
        match to.write_all(&chunk) {
            Ok(()) => {}
            Err(e) if e.kind() == std::io::ErrorKind::BrokenPipe => break,
            Err(e) => panic!("writing the long message: {e}"),
        }
    }
    let r = g.hear();
    assert_eq!(r["code"], "refused");
    // (then nothing more is served: the stream ends)
    assert!(g.from.next_message().unwrap().is_none());
    g.server.take().unwrap().join().unwrap();
    // (a frame that breaks the rules: a reply where a request is wanted)
    let (_, cfg) = profile("broken");
    let mut g = Game::plain(cfg);
    g.hello();
    g.to.as_mut().unwrap().write_all(&frame::put(frame::BUILDER_JSON | frame::REPLY, 0, b"{}").unwrap()).unwrap();
    assert_eq!(g.hear()["code"], "refused");
    assert!(g.from.next_message().unwrap().is_none());
    g.server.take().unwrap().join().unwrap();
    // (a message of exactly the limit is served, as its run of frames)
    let (_, cfg) = profile("long-ok");
    let mut g = Game::plain(cfg);
    g.hello();
    let pad = LINE_MAX - r#"{"id":2,"op":"profile","args":{"x":""}}"#.len();
    let line = format!("{{\"id\":2,\"op\":\"profile\",\"args\":{{\"x\":\"{}\"}}}}", "a".repeat(pad));
    assert_eq!(line.len(), LINE_MAX);
    assert_eq!(g.ask(&line)["ok"], true);
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn profile_says_the_folder_and_the_known_keys() {
    let (d, cfg) = profile("profile");
    let dir = cfg.profile.clone();
    let mut g = Game::plain(cfg);
    g.hello();
    let r = g.ask(r#"{"id":2,"op":"profile"}"#);
    assert_eq!(r["result"]["dir"], dir.to_str().unwrap());
    assert_eq!(r["result"]["name"], "Ann");
    assert_eq!(r["result"]["mods"][0]["id"], "a");
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn set_mods_changes_the_order_on_and_grants_and_never_the_unsafe_tier() {
    let (d, cfg) = profile("set-mods");
    let file = cfg.profile.join("profile.json");
    let mut g = Game::plain(cfg);
    g.hello();
    // (the player's yes in the Mods tab: the confined game cannot write the profile, so its grants come here)
    let r = g.ask(r#"{"id":2,"op":"set_mods","args":{"mods":[{"id":"b","on":true,"granted":["save.read"]},{"id":"a","on":false}]}}"#);
    assert_eq!(r["ok"], true, "{r}");
    let after: Value = serde_json::from_str(&std::fs::read_to_string(&file).unwrap()).unwrap();
    assert_eq!(
        after["mods"],
        json!([{"id":"b","on":true,"granted":["save.read"]},{"id":"a","on":false,"granted":["network"]}]),
        "order, on and b's grant; a's granted kept"
    );
    let before = std::fs::read_to_string(&file).unwrap();
    // (never the unsafe tier, the trust file's)
    let r = g.ask(r#"{"id":7,"op":"set_mods","args":{"mods":[{"id":"a","on":true,"granted":["memory.write"]}]}}"#);
    assert_eq!(r["code"], "refused", "{r}");
    let r = g.ask(r#"{"id":3,"op":"set_mods","args":{"mods":[{"id":"nope","on":true}]}}"#);
    assert_eq!(r["code"], "not_found");
    assert_eq!(g.ask(r#"{"id":4,"op":"set_mods","args":{}}"#)["code"], "bad_args");
    assert_eq!(std::fs::read_to_string(&file).unwrap(), before, "refused: unchanged");
    // (an edit going on: busy, nothing written)
    let held = launcher_profile::EditGuard::take(file.parent().unwrap(), Duration::ZERO).unwrap();
    assert_eq!(g.ask(r#"{"id":5,"op":"set_mods","args":{"mods":[{"id":"a","on":true}]}}"#)["code"], "busy");
    drop(held);
    assert_eq!(g.ask(r#"{"id":6,"op":"set_mods","args":{"mods":[{"id":"a","on":true}]}}"#)["ok"], true);
    drop(launcher_profile::EditGuard::take(file.parent().unwrap(), Duration::ZERO).expect("the lock is let go"));
    // (the game's own change is not told back to it, an other's is)
    std::fs::write(&file, r#"{"v":1,"name":"Ann B","mods":[]}"#).unwrap();
    let r = g.ask(r#"{"id":7,"op":"profile"}"#);
    assert_eq!(r["event"], "profile_changed", "said before the reply: {r}");
    assert_eq!(g.hear()["result"]["name"], "Ann B");
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

/// A game's message box is the builder's to show (the sandboxed game runs no program): a text too long, none, or with a
/// control character is refused before anything is shown.
#[test]
fn a_message_box_s_text_is_checked() {
    let (d, cfg) = profile("message-box");
    let mut g = Game::plain(cfg);
    g.hello();
    for args in [r#"{}"#, r#"{"title":"x","text":""}"#, r#"{"title":"a\u0007","text":"t"}"#] {
        let r = g.ask(&format!(r#"{{"id":7,"op":"message_box","args":{args}}}"#));
        assert_eq!(r["code"], "bad_args", "{args}");
    }
    let long = "x".repeat(5000);
    let r = g.ask(&format!(r#"{{"id":8,"op":"message_box","args":{{"title":"t","text":"{long}"}}}}"#));
    assert_eq!(r["code"], "bad_args");
    drop(g);
    std::fs::remove_dir_all(d).unwrap();
}

/// `restart` is noted for the game's end: a build first when it asks one, else a start again; a bad `build` refused.
#[test]
fn restart_is_noted_with_or_without_a_build() {
    for (args, want) in
        [(r#"{"build":true}"#, Restart::Build), (r#"{"build":false}"#, Restart::Start), ("{}", Restart::Start)]
    {
        let (d, cfg) = profile("restart");
        let mut g = Game::plain(cfg);
        g.hello();
        let r = g.ask(&format!(r#"{{"id":2,"op":"restart","args":{args}}}"#));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(r["result"]["build"], want == Restart::Build);
        assert_eq!(g.end(), Served { restart: want, requests: 2 });
        std::fs::remove_dir_all(d).unwrap();
    }
    let (d, cfg) = profile("restart-bad");
    let mut g = Game::plain(cfg);
    g.hello();
    assert_eq!(g.ask(r#"{"id":2,"op":"restart","args":{"build":"yes"}}"#)["code"], "bad_args");
    assert_eq!(g.end().restart, Restart::No);
    std::fs::remove_dir_all(d).unwrap();
}

/// `longshot-builder game` (any game's hello) builds nothing: a `restart` asking a build is taken as a start again
/// as it is, its answer saying so (`build: false`).
#[test]
fn the_game_command_serves_restart_without_a_build() {
    for args in [r#"{"build":true}"#, r#"{"build":false}"#] {
        let (d, mut cfg) = profile("restart-game");
        cfg.any_stamp = true;
        let mut g = Game::plain(cfg);
        g.hello();
        let r = g.ask(&format!(r#"{{"id":2,"op":"restart","args":{args}}}"#));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(r["result"]["build"], false);
        assert_eq!(g.end().restart, Restart::Start);
        std::fs::remove_dir_all(d).unwrap();
    }
}

#[test]
fn too_many_pending_requests_are_busy_and_cancel_stops_one_by_its_id() {
    let (d, cfg) = profile("busy");
    // (an op that waits until it is cancelled, said as it goes)
    let hook = hook_of(|req, _, events| {
        events(Event::Progress { id: req.id, fraction: 0.5, text: "waiting".into() });
        while !req.is_cancelled() {
            std::thread::sleep(Duration::from_millis(5));
        }
        Err(OpError::new("cancelled", "stopped"))
    });
    let mut g = Game::start(cfg, hook, &["slow"]);
    g.hello();
    for id in 10..10 + PENDING_MAX as u64 {
        g.say(&format!(r#"{{"id":{id},"op":"slow"}}"#));
    }
    // (their progress events: one each, in any order with the rest)
    for _ in 0..PENDING_MAX {
        let e = g.hear();
        assert_eq!(e["event"], "progress");
        assert!(e["id"].as_u64().is_some_and(|i| (10..10 + PENDING_MAX as u64).contains(&i)));
    }
    let r = g.ask(r#"{"id":99,"op":"slow"}"#);
    assert_eq!((r["id"].as_u64(), r["code"].as_str()), (Some(99), Some("busy")));
    // (the same id again while it waits)
    assert_eq!(g.ask(r#"{"id":10,"op":"slow"}"#)["code"], "bad_args");
    // (cancel one: its reply and cancel's own)
    g.say(r#"{"id":50,"op":"cancel","args":{"id":12}}"#);
    let (a, b) = (g.hear(), g.hear());
    let (cancel, slow) = if a["id"] == 50 { (a, b) } else { (b, a) };
    assert_eq!(cancel["result"]["cancelled"], true);
    assert_eq!((slow["id"].as_u64(), slow["code"].as_str()), (Some(12), Some("cancelled")));
    // (an id that waits for nothing)
    assert_eq!(g.ask(r#"{"id":51,"op":"cancel","args":{"id":777}}"#)["result"]["cancelled"], false);
    // (room again: one more is taken)
    g.say(r#"{"id":98,"op":"slow"}"#);
    assert_eq!(g.hear()["event"], "progress");
    // (the rest end: cancelled each)
    for id in (10..10 + PENDING_MAX as u64).filter(|i| *i != 12).chain([98]) {
        g.say(&format!(r#"{{"id":{},"op":"cancel","args":{{"id":{id}}}}}"#, 1000 + id));
    }
    let mut cancelled = 0;
    while cancelled < PENDING_MAX {
        let r = g.hear();
        if r["code"] == "cancelled" {
            cancelled += 1;
        }
    }
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

/// The game of [`a_game_process_says_hello_over_the_end_it_inherits`]: this test program again, started with
/// `LONGSHOT_TEST_GAME` set, whose end is the socket [`build_core::channel::ENV`] names. Says hello and a request that
/// is not allowed, and writes both answers to the file `LONGSHOT_TEST_GAME` names.
#[cfg(unix)]
#[test]
fn as_a_game_process() {
    use std::os::fd::FromRawFd as _;
    let (Ok(out), Ok(fd)) = (std::env::var("LONGSHOT_TEST_GAME"), std::env::var(build_core::channel::ENV)) else {
        return;
    };
    let fd: i32 = fd.parse().unwrap();
    // SAFETY: the descriptor the builder's test passed this process, owned here alone.
    #[allow(unsafe_code)]
    let mut to = unsafe { File::from_raw_fd(fd) };
    let mut from = MessageReader::new(to.try_clone().unwrap(), true);
    say(&mut to, r#"{"id":1,"op":"hello","v":2,"stamp":"test-builder"}"#);
    let a = hear(&mut from);
    say(&mut to, r#"{"id":2,"op":"nope"}"#);
    let b = hear(&mut from);
    std::fs::write(out, format!("{a}\n{b}\n")).unwrap();
}

#[cfg(unix)]
#[test]
fn a_game_process_says_hello_over_the_end_it_inherits() {
    use std::process::Command;
    let (d, cfg) = profile("process");
    let (server, child) = build_core::channel::open().unwrap();
    let out = d.join("heard.txt");
    let mut game = Command::new(std::env::current_exe().unwrap());
    game.args(["--exact", "channel::tests::as_a_game_process", "--test-threads=1"]).env("LONGSHOT_TEST_GAME", &out);
    child.prepare(&mut game);
    let mut running = game.spawn().unwrap();
    drop(child);
    let stop = AtomicBool::new(false);
    let served = serve(cfg, server.reader, server.writer, &stop);
    assert!(running.wait().unwrap().success());
    // (the stream ended with the game: its end closed, the builder's copy of it too)
    assert_eq!(served.requests, 2);
    let heard = std::fs::read_to_string(&out).unwrap();
    let lines: Vec<Value> = heard.lines().map(|l| serde_json::from_str(l).unwrap()).collect();
    assert_eq!(lines[0]["result"]["v"], 2);
    assert_eq!(lines[1]["code"], "unknown_op");
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn nothing_is_said_after_the_game_ends() {
    let (d, cfg) = profile("stop");
    let stop = Arc::new(AtomicBool::new(false));
    let (mut to, mut from, t) = served(cfg, stop.clone());
    say(&mut to, r#"{"id":1,"op":"hello","v":2,"stamp":"test-builder"}"#);
    hear(&mut from);
    // (the game ended: stop is set, and the next message read is not served. Or the builder saw that first and is gone: then
    // it can't be sent, which is the same end)
    stop.store(true, Ordering::SeqCst);
    if let Err(e) = frame::write_message(&mut to, frame::BUILDER_JSON, br#"{"id":2,"op":"profile"}"#) {
        assert_eq!(e.kind(), std::io::ErrorKind::BrokenPipe, "{e}");
    }
    assert_eq!(t.join().unwrap().requests, 1);
    hang_up(to);
    assert!(from.next_message().unwrap().is_none(), "the builder's end is closed");
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn settings_write_writes_the_profile_s_file_alone_whole() {
    let d = scratch("settings-write");
    let prof = d.join("profile");
    std::fs::create_dir_all(&prof).unwrap();
    let p2 = prof.clone();
    let file = Coalesced::new(SETTINGS_EVERY, move |t| settings_put(&p2, t).unwrap());
    let settings_write = |p: &std::path::Path, a: &Value| settings_write(p, a, &file);
    assert!(settings_write(&prof, &json!({ "text": "vsync=1\n" })).is_ok());
    file.flush();
    assert_eq!(std::fs::read_to_string(prof.join("settings").join("settings.toml")).unwrap(), "vsync=1\n");
    // (the game never names the path; anything but text alone, a NUL or too much text refused)
    let bad = |a: Value| settings_write(&prof, &a).unwrap_err().code;
    assert_eq!(bad(json!({ "text": "a=1\n", "path": "/etc/passwd" })), "bad_args");
    assert_eq!(bad(json!({ "text": 3 })), "bad_args");
    assert_eq!(bad(json!({ "text": "a\u{0}b" })), "refused");
    assert_eq!(bad(json!({ "text": "x".repeat(SETTINGS_MAX + 1) })), "refused");
    assert_eq!(std::fs::read_to_string(prof.join("settings").join("settings.toml")).unwrap(), "vsync=1\n");
    // (an unreadable file kept beside itself by the builder: keep alone, never with a path or text)
    assert!(settings_write(&prof, &json!({ "keep": "unreadable" })).is_ok());
    assert_eq!(std::fs::read_to_string(prof.join("settings").join("settings.toml.unreadable")).unwrap(), "vsync=1\n");
    assert_eq!(bad(json!({ "keep": "unreadable", "text": "a=1\n" })), "bad_args");
    assert_eq!(bad(json!({ "keep": "/etc/passwd" })), "bad_args");
}

/// `settings_write` never waits: a game writing in a loop has its newest text written, at most once a period, and
/// the last one at the end.
#[test]
fn settings_writes_are_coalesced_and_never_wait() {
    let seen = Arc::new(Mutex::new(Vec::<String>::new()));
    let s2 = seen.clone();
    let c = Coalesced::new(Duration::from_millis(60), move |t| s2.lock().unwrap().push(t.to_owned()));
    let start = std::time::Instant::now();
    for k in 0..50 {
        c.put(format!("v{k}"));
    }
    assert!(start.elapsed() < Duration::from_millis(50), "the op returns at once: {:?}", start.elapsed());
    std::thread::sleep(Duration::from_millis(200));
    let got = seen.lock().unwrap().clone();
    assert!(got.len() <= 2 && got.last().map(String::as_str) == Some("v49"), "at once, then only the newest: {got:?}");
    c.put("w".into());
    c.flush();
    assert_eq!(seen.lock().unwrap().last().map(String::as_str), Some("w"), "nothing waiting lost at the end");
}

/// One writer: a slow write (an fsync on an HDD) never holds the game's call, and an older text being written when the
/// channel ends never lands after the newest (`flush` once wrote beside the writer thread).
#[test]
fn settings_writes_have_one_writer_and_the_newest_lands_last() {
    let seen = Arc::new(Mutex::new(Vec::<String>::new()));
    let s2 = seen.clone();
    let c = Coalesced::new(Duration::from_millis(40), move |t| {
        std::thread::sleep(Duration::from_millis(150));
        s2.lock().unwrap().push(t.to_owned());
    });
    let start = std::time::Instant::now();
    c.put("a".into());
    c.put("b".into());
    assert!(start.elapsed() < Duration::from_millis(100), "the op never writes: {:?}", start.elapsed());
    std::thread::sleep(Duration::from_millis(200)); // (a written; b being written)
    c.put("c".into());
    c.flush();
    let got = seen.lock().unwrap().clone();
    assert_eq!(got.last().map(String::as_str), Some("c"), "the newest last: {got:?}");
    assert!(!got.contains(&"a".to_owned()) || got.iter().position(|t| t == "a") < got.iter().position(|t| t == "c"));
}

/// A mod the game switches on that asks for the network is asked about in the builder's own window ([`Config::confirm`],
/// never the game's): a yes is kept in the trust file's `"net"`, a no keeps it without network; a mod already on, or
/// switched off, is not asked about.
#[test]
fn switching_on_a_network_mod_asks_the_player_in_the_builder_s_window() {
    let (d, mut cfg) = profile("net-confirm");
    let api = api::bindings::API_VERSION;
    let put = |dir: &str, id: &str| {
        let m = cfg.profile.join("mods").join(dir);
        std::fs::create_dir_all(&m).unwrap();
        std::fs::write(m.join("main.js"), "1").unwrap();
        std::fs::write(
            m.join("mod.toml"),
            format!("id = \"{id}\"\nname = \"X\"\nversion = \"1.0.0\"\napi = \"{api}\"\nruntime = \"js\"\nentry = \"main.js\"\npermissions = [\"net:*\", \"net.lan\"]\n"),
        )
        .unwrap();
    };
    put("a", "mooki/a");
    put("b", "mooki/b");
    std::fs::write(
        cfg.profile.join("profile.json"),
        r#"{"v":1,"mods":[{"id":"mooki/a","on":true},{"id":"mooki/b","on":false}]}"#,
    )
    .unwrap();
    let asked = Arc::new(Mutex::new(Vec::<String>::new()));
    let a2 = asked.clone();
    cfg.confirm = Arc::new(move |c: &Confirmation| {
        a2.lock().unwrap().push(c.facts.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(";"));
        true
    });
    let trust = cfg.profile.join("trust.json");
    let from = |dir: &str| {
        ::code_mods::from_content(&::code_mods::InTree {
            tree: &::code_mods::Fs,
            dir: &cfg.profile.join("mods").join(dir),
        })
    };
    let (fa, fb) = (from("a"), from("b"));
    let mut g = Game::plain(cfg);
    g.hello();
    // (b switched on: asked; a already on: not)
    let r =
        g.ask(r#"{"id":2,"op":"set_mods","args":{"mods":[{"id":"mooki/a","on":true},{"id":"mooki/b","on":true}]}}"#);
    assert_eq!(r["ok"], true, "{r}");
    let until = std::time::Instant::now() + Duration::from_secs(10);
    while api::loader::trust::net_confirmed(std::fs::read(&trust).ok().as_deref(), "mooki/b", &fb).is_empty() {
        assert!(std::time::Instant::now() < until, "no confirmation kept: {:?}", asked.lock().unwrap());
        std::thread::sleep(Duration::from_millis(20));
    }
    assert_eq!(*asked.lock().unwrap(), vec!["Mod=mooki/b;Name=X;Network=net:*, net.lan".to_owned()]);
    assert_eq!(
        api::loader::trust::net_confirmed(std::fs::read(&trust).ok().as_deref(), "mooki/b", &fb),
        ["net:*", "net.lan"]
    );
    assert!(
        api::loader::trust::net_confirmed(std::fs::read(&trust).ok().as_deref(), "mooki/a", &fa).is_empty(),
        "a was on already"
    );
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

/// set_mods refuses the unsafe tier's grants by the same list as the trust file's.
#[test]
fn set_mods_s_unsafe_tier_is_the_trust_file_s() {
    assert_eq!(launcher_profile::UNSAFE_TIER, api::loader::trust::UNSAFE);
}

/// A second mod switched on while the first one's question is on screen is asked about too (queued, never dropped);
/// a "no" holds for the run, so a game switching a mod off and on in a loop never asks again.
#[test]
fn network_questions_are_queued_and_a_no_holds_for_the_run() {
    let (d, mut cfg) = profile("net-queue");
    let api = api::bindings::API_VERSION;
    for (dir, id) in [("a", "mooki/a"), ("b", "mooki/b")] {
        let m = cfg.profile.join("mods").join(dir);
        std::fs::create_dir_all(&m).unwrap();
        std::fs::write(m.join("main.js"), "1").unwrap();
        std::fs::write(
            m.join("mod.toml"),
            format!("id = \"{id}\"\nname = \"X\"\nversion = \"1.0.0\"\napi = \"{api}\"\nruntime = \"js\"\nentry = \"main.js\"\npermissions = [\"net:*\"]\n"),
        )
        .unwrap();
    }
    std::fs::write(
        cfg.profile.join("profile.json"),
        r#"{"v":1,"mods":[{"id":"mooki/a","on":false},{"id":"mooki/b","on":false}]}"#,
    )
    .unwrap();
    let asked = Arc::new(Mutex::new(Vec::<String>::new()));
    let gate = Arc::new(Mutex::new(()));
    let held = gate.lock().unwrap();
    let (a2, g2) = (asked.clone(), gate.clone());
    cfg.confirm = Arc::new(move |c: &Confirmation| {
        a2.lock().unwrap().push(c.facts[0].1.clone());
        drop(g2.lock().unwrap());
        false
    });
    let mut g = Game::plain(cfg);
    g.hello();
    let set = |g: &mut Game, id: u32, a: bool, b: bool| {
        let r = g.ask(&format!(
            r#"{{"id":{id},"op":"set_mods","args":{{"mods":[{{"id":"mooki/a","on":{a}}},{{"id":"mooki/b","on":{b}}}]}}}}"#
        ));
        assert_eq!(r["ok"], true, "{r}");
    };
    set(&mut g, 2, true, false);
    let until = std::time::Instant::now() + Duration::from_secs(10);
    while asked.lock().unwrap().is_empty() {
        assert!(std::time::Instant::now() < until, "a not asked");
        std::thread::sleep(Duration::from_millis(10));
    }
    set(&mut g, 3, true, true); // (b, while a's question is on screen)
    drop(held);
    while asked.lock().unwrap().len() < 2 {
        assert!(std::time::Instant::now() < until, "b dropped: {:?}", asked.lock().unwrap());
        std::thread::sleep(Duration::from_millis(10));
    }
    for k in 0..6 {
        set(&mut g, 4 + k * 2, false, false);
        set(&mut g, 5 + k * 2, true, true);
    }
    std::thread::sleep(Duration::from_millis(300));
    assert_eq!(*asked.lock().unwrap(), ["mooki/a", "mooki/b"], "each once, a no for the run");
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}

/// A mod copied into `mods/` while the game runs: the list does not name it, and its switch is kept all the same (the
/// builder writes it down from its own reading first). One that is not there still is refused.
#[test]
fn set_mods_keeps_the_switch_of_a_mod_copied_in_since_the_start() {
    let (d, cfg) = profile("set-mods-copied");
    let file = cfg.profile.join("profile.json");
    let romfs = cfg.profile.join("mods/grass/romfs");
    let mut g = Game::plain(cfg);
    g.hello();
    std::fs::create_dir_all(&romfs).unwrap();
    std::fs::write(romfs.join("x.bin"), "x").unwrap();
    let r = g.ask(r#"{"id":2,"op":"set_mods","args":{"mods":[{"id":"local/grass","on":true}]}}"#);
    assert_eq!(r["ok"], true, "{r}");
    let after: Value = serde_json::from_str(&std::fs::read_to_string(&file).unwrap()).unwrap();
    assert_eq!(after["mods"][0], json!({"id":"local/grass","path":"mods/grass","on":true}), "{after}");
    let r = g.ask(r#"{"id":3,"op":"set_mods","args":{"mods":[{"id":"local/nope","on":true}]}}"#);
    assert_eq!(r["code"], "not_found", "{r}");
    g.end();
    std::fs::remove_dir_all(d).unwrap();
}
