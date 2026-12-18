//! [`QuickJsHost`]: the script engine as the loader drives it (`api::script::ScriptHost`), all on the main thread.
//!
//! It holds the running mods' runtimes in load order (events reach them in that order), the frame's budgets across
//! them, the promises' settlements, and the workers' pool. Each of its calls lends the runtimes the API's services and
//! the main thread's token for its length (crate::qjs::lend), so a script's call into the API reaches them. The lend is
//! shared: a callback a service calls now may call the API again.

use std::collections::VecDeque;
use std::rc::Rc;
use std::sync::Arc;

use api::bindings::ApiServices;
use api::call::{HeapCharge, Settled, Settlements};
use api::error::ApiResult;
use api::script::{ExportCall, ExportOutcome, ScriptHost, ScriptMod, StartError};
use api::services::Services;
use api::value::Handle;
use api::{CallbackId, ModId, Value};
use game_sites::MainThread;
use host_sys::time::now_ns;

use crate::bind;
use crate::engine::{Limits, RuntimeHost};
use crate::limits::{
    ALL_FRAME_WARN_NS, CALLBACK_NS, ENTRY_NS, MOD_FRAME_FAULT_NS, SETTLE_A_FRAME, SETTLE_NS, SYSTEM_CALLBACK_NS,
    SYSTEM_FRAME_FAULT_NS, WARN_EVERY_NS,
};
use crate::natives::NativeSpec;
use crate::runtime::{HostHooks, InspectLog, InspectNumbers, ModState, ModStats, Shared};
use crate::worker::{Pool, WorkerServices};

/// The script engine of the game's mods.
pub struct QuickJsHost {
    shared: Rc<Shared>,
    pool: Arc<Pool>,
    running: Vec<Rc<ModState>>,
    backlog: VecDeque<(u64, Settled)>,
    all_warned: i64,
    limits: Limits,
    live: Option<LiveRun>,
    /// The mods stopped by the loader since the last reap: the reap tells it of them, as of the mods that stopped
    /// themselves.
    stopped_now: Vec<(ModId, api::script::Stop)>,
    /// Each event's listener name, as a fault names it (`bind::listener_where`): made once, not each fire.
    listener_names: Vec<Option<Rc<str>>>,
    /// `HOS_EVENT_STATS=1`: the events that reached a listener, counted, and logged once after
    /// [`EVENT_STATS_AFTER`] frames: which still fire in steady play.
    event_stats: Option<EventStats>,
}

/// Frames after which the event counts are logged (`HOS_EVENT_STATS`).
const EVENT_STATS_AFTER: u64 = 3600;

/// The events fired to a listener since the counts began: (event, fires, listeners' calls).
struct EventStats {
    from: u64,
    fires: std::collections::BTreeMap<usize, (u64, u64, std::collections::BTreeSet<String>)>,
}

/// A run of one mod's tests: a live one (the control bridge's `mod_test`), or one of the game's test mode
/// (`--mod-tests`, `longshot-game::mod_tests`).
struct LiveRun {
    runner: Option<Rc<ModState>>,
    filter: Option<String>,
    done: Option<Result<crate::testing::Report, String>>,
}

/// Where a run of one mod's tests is, its report whole (the game's test mode's).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ReportPoll {
    /// No run.
    None,
    /// Its tests still run.
    Running,
    /// Done: its runner's report.
    Done(crate::testing::Report),
    /// It ended without a report, and why.
    Failed(String),
}

/// Where a live test run is.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum TestPoll {
    /// No live run.
    None,
    /// Its tests still run.
    Running,
    /// Done: its results in `results.json`'s shape.
    Done(String),
    /// It ended without results, and why.
    Failed(String),
}

impl QuickJsHost {
    /// The host over the generated tables, with the services' native members of Longshot's JavaScript (the game's:
    /// [`crate::NATIVES`]), the hooks (the game's: [`crate::ServiceHooks`]), and what a worker's runtime calls the API
    /// with.
    #[must_use]
    pub fn new(natives: &'static [NativeSpec], hooks: Box<dyn HostHooks>, worker_services: WorkerServices) -> Self {
        let tables = bind::tables::tables();
        let shared = Shared::new(tables, natives, hooks, Arc::new(Settlements::default()));
        let pool = Pool::new(tables, natives, worker_services);
        *shared.pool.borrow_mut() = Some(Arc::clone(&pool));
        Self {
            shared,
            pool,
            running: Vec::new(),
            backlog: VecDeque::new(),
            all_warned: 0,
            limits: Limits::default(),
            live: None,
            stopped_now: Vec::new(),
            listener_names: Vec::new(),
            event_stats: std::env::var_os("HOS_EVENT_STATS")
                .is_some_and(|v| v == "1")
                .then(|| EventStats { from: 0, fires: std::collections::BTreeMap::new() }),
        }
    }

    /// Where the API's promises are settled, from any thread: the services make their promises' answers there.
    #[must_use]
    pub fn settlements(&self) -> Arc<Settlements> {
        Arc::clone(&self.shared.settlements)
    }

    /// The TypeScript compiler: the loader prepares the system mods' modules through it, on its own thread.
    #[must_use]
    pub fn ts(&self) -> Arc<crate::ts::Compiler> {
        Arc::clone(&self.shared.ts)
    }

    /// The inspector's log of every fault and stop (`modinspect_log`).
    pub fn set_inspect_log(&self, f: InspectLog) {
        *self.shared.inspect_log.borrow_mut() = Some(f);
    }

    fn lend<R>(&self, main: &MainThread, services: &Services, f: impl FnOnce() -> R) -> R {
        lend_to(&self.shared, main, services, f)
    }

    fn find(&self, id: &ModId) -> Option<&Rc<ModState>> {
        self.running.iter().find(|m| &m.id == id)
    }

    /// A running mod's runtime that is not stopped.
    fn find_live(&self, id: &ModId) -> Option<&Rc<ModState>> {
        self.running.iter().find(|m| &m.id == id && !m.stopped.get())
    }

    /// The running mods, in load order.
    #[must_use]
    pub fn running(&self) -> Vec<ModId> {
        self.running.iter().filter(|m| !m.stopped.get()).map(|m| m.id.clone()).collect()
    }

    /// A running mod's numbers as the last frame's end made them (the Mods tab's).
    #[must_use]
    pub fn stats(&self, id: &ModId) -> Option<ModStats> {
        self.find(id).map(|m| m.stats())
    }

    /// What `inspect()` reads of a running mod beyond its stats.
    #[must_use]
    pub fn inspect(&self, id: &ModId) -> Option<InspectNumbers> {
        self.find(id).map(|m| m.inspect_numbers())
    }

    fn feature_on(&self, services: &Services, f: Option<api::bindings::Feature>) -> bool {
        f.is_none_or(|f| services.has(f))
    }

    fn fire_one(
        &mut self,
        main: &MainThread,
        services: &Services,
        ei: usize,
        handle: Option<Handle>,
        payload: &Value,
        to: Option<&ModId>,
    ) {
        let t = self.shared.tables;
        let Some(ev) = t.events.get(ei) else { return };
        if !self.feature_on(services, ev.feature) || ev.handle.is_some() != handle.is_some() {
            return;
        }
        // (no mod listens: nothing made, nothing lent; the common case of most of a frame's events)
        let listeners = self.running.iter().filter(|m| !m.stopped.get() && bind::listens(m, ei)).count();
        if listeners == 0 {
            return;
        }
        if self.listener_names.len() <= ei {
            self.listener_names.resize(ei + 1, None);
        }
        let at = Rc::clone(self.listener_names[ei].get_or_insert_with(|| bind::listener_where(t, ei).into()));
        if let Some(st) = self.event_stats.as_mut() {
            let e = st.fires.entry(ei).or_default();
            e.0 += 1;
            e.1 += listeners as u64;
            for m in self.running.iter().filter(|m| !m.stopped.get() && bind::listens(m, ei)) {
                if !e.2.contains(m.id.as_str()) {
                    e.2.insert(m.id.to_string());
                }
            }
        }
        let round = self.shared.fire_round.get() + 1;
        self.shared.fire_round.set(round);
        let mods: Vec<Rc<ModState>> =
            self.running.iter().filter(|m| to.is_none_or(|id| &m.id == id)).cloned().collect();
        self.lend(main, services, || {
            for m in &mods {
                bind::fire_mod(m, ei, handle, payload, round, &at);
            }
        });
    }

    /// A filter's round: each mod's subscribers in load order (each mod's in the order it subscribed), then the
    /// exclusive one (the claim's holder's); each sees what the one before left. The draft as the last left it, or
    /// `None` when one cancelled.
    fn filter_round(&mut self, main: &MainThread, services: &Services, filter: usize, draft: Value) -> Option<Value> {
        let t = self.shared.tables;
        let fd = t.filters.get(filter)?;
        if !self.feature_on(services, fd.feature) {
            return Some(draft);
        }
        let at = t.member_what(Some(fd.ns), fd.name, " filter");
        let round = self.shared.fire_round.get() + 1;
        self.shared.fire_round.set(round);
        let mods = self.running.clone();
        let mut draft = draft;
        let go_on = self.lend(main, services, || {
            for exclusive in [false, true] {
                for m in &mods {
                    if m.stopped.get() {
                        continue;
                    }
                    let granted = fd.permission.is_none_or(|p| services.delivers(&m.id, p));
                    if !granted {
                        continue;
                    }
                    let n = m.bind.borrow().subs.len();
                    for i in 0..n {
                        if m.stopped.get() {
                            break;
                        }
                        let f = {
                            let b = m.bind.borrow();
                            let Some(s) = b.subs.get(i) else { break };
                            if s.kind != bind::SubKind::Filter(filter) || s.round == round || s.exclusive != exclusive {
                                continue;
                            }
                            match &s.func {
                                Some(f) => f.clone(),
                                None => continue,
                            }
                        };
                        if !bind::run_filter(m, filter, &f, &mut draft, &at) {
                            return false;
                        }
                    }
                }
            }
            true
        });
        go_on.then_some(draft)
    }

    /// The together step of the acquire phase: what every running mod's workers posted, and their faults, delivered.
    pub fn workers(&mut self, main: &MainThread, services: &mut Services) {
        let mods = self.running.clone();
        let pool = Arc::clone(&self.pool);
        self.lend(main, services, || {
            for m in &mods {
                if !m.stopped.get() {
                    pool.frame(m);
                }
            }
        });
    }

    /// Waits until every worker has run what it was given (a fake game's, `mod test`: it runs the workers'
    /// turns between its frames, so what a worker answers is there at the next together step, every run alike); at
    /// most `limit`. `false` when one still runs then.
    pub fn workers_settle(&self, limit: std::time::Duration) -> bool {
        self.pool.settle(limit)
    }

    /// The control bridge's `mod_eval` started in mod `id`: its serial, or why not.
    pub fn eval_start(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        code: &str,
    ) -> Result<i32, String> {
        let Some(m) = self.find(id).cloned() else { return Err("the mod is not running".into()) };
        self.lend(main, services, || crate::eval::start(&m, code))
    }

    /// Where eval `serial` of mod `id` is (its default export's JSON at most `max` bytes).
    pub fn eval_poll(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        serial: i32,
        max: usize,
    ) -> crate::eval::EvalPoll {
        let Some(m) = self.find(id).cloned() else {
            return crate::eval::EvalPoll::Failed { error: "the eval was let go".into(), stack: String::new() };
        };
        self.lend(main, services, || crate::eval::poll(&m, serial, max))
    }

    /// A live run of mod `id`'s tests started (its folder `root`; `filter`: the text a test's name holds to run): its
    /// runner made and its entry run now. The services must grant the runner, `tests:<id>`,
    /// [`crate::testing::RUNNER_GRANTS`].
    pub fn start_tests(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        root: &std::path::Path,
        filter: Option<&str>,
        hooks: Rc<dyn crate::testing::TestHooks>,
    ) -> Result<(), String> {
        let files = crate::testing::find_tests(root);
        self.start_runner(main, services, id, root, files, filter, hooks, true)
    }

    /// A run of mod `id`'s tests for the game's test mode (`--mod-tests`): as [`Self::start_tests`], every test, its
    /// report taken whole with [`Self::poll_report`].
    pub fn start_batch_tests(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        root: &std::path::Path,
        hooks: Rc<dyn crate::testing::TestHooks>,
    ) -> Result<(), String> {
        let files = crate::testing::find_tests(root);
        self.start_runner(main, services, id, root, files, None, hooks, false)
    }

    /// A run of mod `id`'s tests on a fake game (`Longshot.exe mod test`, whose `hooks` are the fake game's): as
    /// [`Self::start_batch_tests`], over the test `files` given (paths under `root`), `filter` the text a test's name
    /// holds to run; the report taken with [`Self::poll_report`].
    #[allow(clippy::too_many_arguments)]
    pub fn start_fake_tests(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        root: &std::path::Path,
        files: Vec<String>,
        filter: Option<&str>,
        hooks: Rc<dyn crate::testing::TestHooks>,
    ) -> Result<(), String> {
        self.start_runner(main, services, id, root, files, filter, hooks, false)
    }

    #[allow(clippy::too_many_arguments)]
    fn start_runner(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        root: &std::path::Path,
        files: Vec<String>,
        filter: Option<&str>,
        hooks: Rc<dyn crate::testing::TestHooks>,
        live: bool,
    ) -> Result<(), String> {
        if self.live.as_ref().is_some_and(|l| l.runner.is_some()) {
            return Err(format!("the tests of {id} run now: one live run at a time"));
        }
        if files.is_empty() {
            return Err(
                "no test files: test/*.test.ts (or .js), run as they are: the game compiles TypeScript itself".into()
            );
        }
        let n = files.len();
        let src = crate::testing::entry_source(&files);
        // (the runner holds the mod's grants alone, as they change: its tests run as the mod does; its setup API adds
        // the runner's own for each of its calls, testing.rs's native.setup)
        let setup = api::perms::Grants::from_names(crate::testing::RUNNER_GRANTS.iter().copied());
        services.perms.get_mut().runner_of(&format!("tests:{id}"), id.as_str(), setup);
        let host = RuntimeHost::for_mod(ModId::new(format!("tests:{id}")), root.to_path_buf(), false);
        let limits = self.limits;
        let shared = Rc::clone(&self.shared);
        let filter = filter.filter(|f| !f.is_empty()).map(str::to_string);
        let made = self.lend(main, services, || -> Result<Rc<ModState>, String> {
            let m = crate::runtime::make(host, &limits, &shared).map_err(|e| e.to_string())?;
            m.tests.set(true);
            {
                let mut t = m.testing.borrow_mut();
                t.filter.clone_from(&filter);
                t.hooks = Some(hooks);
            }
            let entry = format!("/{}", crate::testing::ENTRY_NAME);
            m.made.borrow_mut().push(crate::runtime::MadeSource { name: entry, src });
            if let Err(why) = m.run_entry(crate::testing::ENTRY_NAME, ENTRY_NS) {
                Self::destroy(&m);
                return Err(why);
            }
            if m.stopped.get() {
                let why = m.stop_why.borrow().clone();
                Self::destroy(&m);
                return Err(why);
            }
            Ok(m)
        })?;
        host_sys::log::info(&format!(
            "mod tests: {id}: {n} test file{} of test/ run{}{}",
            if n == 1 { "" } else { "s" },
            if live { " live (the control bridge's mod_test)" } else { "" },
            filter.as_ref().map_or(String::new(), |f| format!(", the tests named with {f}"))
        ));
        self.running.push(Rc::clone(&made));
        self.live = Some(LiveRun { runner: Some(made), filter, done: None });
        Ok(())
    }

    /// The live run looked at, before the mods' frame: a runner that reported is stopped (the reap takes it), one that
    /// stopped before it reported ended without results.
    pub fn tests_frame(&mut self) {
        let Some(l) = &mut self.live else { return };
        let Some(r) = l.runner.clone() else { return };
        let report = r.testing.borrow().report.clone();
        if let Some(report) = report {
            r.stop("its tests are done");
            l.done = Some(Ok(report));
            l.runner = None;
        } else if r.stopped.get() {
            l.done = Some(Err(format!("the test runner stopped before its tests ended: {}", r.stop_why.borrow())));
            l.runner = None;
        }
    }

    /// A fake game's step told to its runner (`Longshot.exe mod test`): its `native.onStep` listener called with `kind`
    /// (`"frame"` after a whole frame, `"start"` after the mod's start) and `info` (JSON text), under `budget_ns` and
    /// outside the frame's budget (a test's own code between two of the fake game's steps). `false`: no runner, or no
    /// listener.
    pub fn tests_step(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        kind: &str,
        info: &str,
        budget_ns: i64,
    ) -> bool {
        let Some(r) = self.live.as_ref().and_then(|l| l.runner.clone()) else { return false };
        let Some(f) = r.testing.borrow().step.clone() else { return false };
        self.lend(main, services, || {
            let args = match (r.cx.string(kind), r.cx.string(info)) {
                (Ok(k), Ok(i)) => [k, i],
                _ => return false,
            };
            r.uncounted.set(true);
            let ok = r.call(&f, &args, "the test runner's step", budget_ns);
            r.uncounted.set(false);
            ok
        })
    }

    /// Where the live run is; a finished one is handed over once.
    pub fn poll_tests(&mut self) -> TestPoll {
        let Some(l) = &mut self.live else { return TestPoll::None };
        match l.done.take() {
            Some(Ok(report)) => {
                let json = crate::testing::live_results(&report, l.filter.as_deref());
                self.live = None;
                TestPoll::Done(json)
            }
            Some(Err(why)) => {
                self.live = None;
                TestPoll::Failed(why)
            }
            None if l.runner.is_some() => TestPoll::Running,
            None => TestPoll::None,
        }
    }

    /// Where the run is, its report whole; a finished one is handed over once.
    pub fn poll_report(&mut self) -> ReportPoll {
        let Some(l) = &mut self.live else { return ReportPoll::None };
        match l.done.take() {
            Some(Ok(report)) => {
                self.live = None;
                ReportPoll::Done(report)
            }
            Some(Err(why)) => {
                self.live = None;
                ReportPoll::Failed(why)
            }
            None if l.runner.is_some() => ReportPoll::Running,
            None => ReportPoll::None,
        }
    }

    /// The live run let go: its runner stopped, its results not wanted.
    pub fn cancel_tests(&mut self) {
        if let Some(r) = self.live.take().and_then(|l| l.runner) {
            r.stop("its live run was let go");
        }
    }

    /// Why `m` stopped, as the reap tells it.
    fn stop_of(m: &ModState) -> api::script::Stop {
        api::script::Stop { why: m.stop_why.borrow().clone(), faults: m.stop_faults.borrow().clone() }
    }

    fn destroy(m: &Rc<ModState>) {
        m.cx.update_stack_top();
        // (its promises never settled, let go: a reader still sending one's answer in parts stops)
        let unsettled: Vec<u64> = m.bind.borrow().promises.iter().map(|p| p.id).collect();
        for id in unsettled {
            m.shared.settlements.let_go(id);
        }
        m.destroy();
    }
}

/// The services and the main thread's token lent to the runtimes of `shared` while `f` runs: the thunks' view of them
/// (`dyn ApiServices`), the set itself (the natives', the hooks'), and the token.
fn lend_to<R>(shared: &Shared, main: &MainThread, services: &Services, f: impl FnOnce() -> R) -> R {
    let thunks: &dyn ApiServices = services;
    shared.main.lend(main, || shared.full.lend(services, || shared.services.lend(thunks, f)))
}

impl ScriptHost for QuickJsHost {
    fn site_runtime(
        &mut self,
        code: api::script::SiteCode,
    ) -> Result<std::sync::Arc<dyn api::script::SiteRuntime>, String> {
        Ok(std::sync::Arc::new(crate::sites::Sites::new(&code)?))
    }

    fn start(&mut self, main: &MainThread, services: &mut Services, m: &ScriptMod) -> Result<(), StartError> {
        let host = RuntimeHost::for_mod(m.id.clone(), m.root.clone(), m.system);
        let limits = self.limits;
        let shared = Rc::clone(&self.shared);
        let made = self.lend(main, services, || -> Result<Rc<ModState>, String> {
            let state = crate::runtime::make(host, &limits, &shared).map_err(|e| e.to_string())?;
            if let Err(why) = state.run_entry(&m.entry, ENTRY_NS) {
                Self::destroy(&state);
                return Err(why);
            }
            if state.stopped.get() {
                let why = state.stop_why.borrow().clone();
                Self::destroy(&state);
                return Err(why);
            }
            Ok(state)
        });
        match made {
            Ok(state) => {
                self.running.push(state);
                Ok(())
            }
            Err(why) => Err(StartError(why)),
        }
    }

    fn check(&mut self, m: &ScriptMod) -> Result<(), String> {
        crate::ts::check_folder(&self.shared.ts, &m.root, m.system)
    }

    fn frame_begin(&mut self, _main: &MainThread, frame: u64) {
        self.shared.frame.set(frame);
        for m in &self.running {
            m.frame_begin();
        }
    }

    fn fire(&mut self, main: &MainThread, services: &mut Services, event: u16, payload: &Value, to: Option<&ModId>) {
        let ei = usize::from(event);
        let to_mod = self.shared.tables.events.get(ei).is_some_and(|e| e.to_mod);
        if to_mod && to.is_none() {
            return; // (an event of scope "mod" goes to one mod at a time)
        }
        self.fire_one(main, services, ei, None, payload, to);
    }

    fn settle(&mut self, main: &MainThread, services: &mut Services) {
        self.backlog.extend(self.shared.settlements.take(main));
        if self.backlog.is_empty() {
            return;
        }
        let mods = self.running.clone();
        let t0 = now_ns();
        let backlog = &mut self.backlog;
        let shared = Rc::clone(&self.shared);
        lend_to(&shared, main, services, || {
            // (what the settlements of one frame may cost, all mods together; the rest wait, in order)
            // (a part counts as one settlement)
            let mut done = 0;
            while done < SETTLE_A_FRAME && now_ns() - t0 < SETTLE_NS {
                let Some((id, settled)) = backlog.pop_front() else { break };
                for m in &mods {
                    if bind::settle(m, id, &settled) {
                        break;
                    }
                }
                if let Settled::Part { json, .. } = &settled {
                    // (handed to its mod, or dropped with its promise)
                    shared.settlements.handed(main, json.as_str().len());
                }
                done += 1;
            }
            if done > 0 {
                shared.settlements.taken(main);
            }
        });
    }

    fn frame_end(&mut self, _main: &MainThread) {
        let now = now_ns();
        let frame = self.shared.frame.get();
        if let Some(st) = self.event_stats.as_mut() {
            if st.from == 0 {
                st.from = frame.max(1);
            } else if frame >= st.from + EVENT_STATS_AFTER {
                let t = self.shared.tables;
                let n = frame - st.from;
                let mut parts: Vec<String> = st
                    .fires
                    .iter()
                    .map(|(&ei, (fires, calls, by))| {
                        let by: Vec<&str> = by.iter().map(String::as_str).collect();
                        format!(
                            "{} {fires} fires ({calls} listeners' calls; by {})",
                            bind::listener_where(t, ei),
                            by.join(" ")
                        )
                    })
                    .collect();
                if parts.is_empty() {
                    parts.push("none".into());
                }
                host_sys::log::info(&format!("script events in {n} frames: {}", parts.join(", ")));
                self.event_stats = None; // (once a run)
            }
        }
        let mut all = 0;
        for m in &self.running {
            all += m.frame_end(now, frame);
        }
        if all > ALL_FRAME_WARN_NS && now - self.all_warned > WARN_EVERY_NS {
            self.all_warned = now;
            host_sys::log::warn(&format!(
                "script runtime: the mods' scripts ran {:.1} ms of CPU together in one frame (more than {} ms is warned \
                 about)",
                all as f64 / 1e6,
                ALL_FRAME_WARN_NS / 1_000_000
            ));
        }
    }

    fn stop(&mut self, _main: &MainThread, id: &ModId, why: &str) {
        let Some(i) = self.running.iter().position(|m| &m.id == id) else { return };
        let m = self.running.remove(i);
        if !m.stopped.get() {
            m.stopped.set(true);
            *m.stop_why.borrow_mut() = why.to_string();
        }
        // (told at the next reap, as the trait says: the loader undoes what it made there)
        self.stopped_now.push((m.id.clone(), Self::stop_of(&m)));
        Self::destroy(&m);
    }

    fn reap(&mut self, _main: &MainThread) -> Vec<(ModId, api::script::Stop)> {
        self.tests_frame();
        let mut gone = std::mem::take(&mut self.stopped_now);
        let mut keep = Vec::with_capacity(self.running.len());
        for m in self.running.drain(..) {
            if m.stopped.get() && m.depth.get() == 0 {
                gone.push((m.id.clone(), Self::stop_of(&m)));
                Self::destroy(&m);
            } else {
                keep.push(m);
            }
        }
        self.running = keep;
        gone
    }

    fn fire_handle(&mut self, main: &MainThread, services: &mut Services, event: u16, handle: Handle, payload: &Value) {
        self.fire_one(main, services, usize::from(event), Some(handle), payload, None);
    }

    fn filter(&mut self, main: &MainThread, services: &mut Services, filter: u16, draft: Value) -> Option<Value> {
        self.filter_round(main, services, usize::from(filter), draft)
    }

    fn listened(&self, event: u16) -> bool {
        let ei = usize::from(event);
        self.running.iter().any(|m| !m.stopped.get() && bind::listens(m, ei))
    }

    fn filter_subscribed(&self, filter: u16) -> usize {
        self.running.iter().map(|m| bind::filter_subscribed(m, usize::from(filter))).sum()
    }

    fn subscriptions(&self, event: u16) -> Vec<(ModId, Option<Value>)> {
        self.running.iter().flat_map(|m| bind::subscriptions(m, usize::from(event))).collect()
    }

    fn call_kept(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        cb: CallbackId,
        args: &[Value],
        at: &str,
    ) -> Option<Value> {
        let m = self.find(id).cloned()?;
        self.lend(main, services, || bind::callback_call(&m, cb.0, args, at))
    }

    fn call_kept_long(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        cb: CallbackId,
        args: &[Value],
        at: &str,
        budget_ns: i64,
    ) -> Option<Value> {
        let m = self.find(id).cloned()?;
        self.lend(main, services, || bind::callback_call_long(&m, cb.0, args, at, budget_ns))
    }

    fn callback_live(&self, id: &ModId, cb: CallbackId) -> bool {
        self.find(id).is_some_and(|m| bind::callback_live(m, cb.0))
    }

    fn release_callback(&mut self, id: &ModId, cb: CallbackId) {
        if let Some(m) = self.find(id).cloned() {
            bind::slot_free(&m, cb.0);
        }
    }

    fn hook_filter(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        cb: CallbackId,
        draft: Value,
        answer: bool,
        at: &str,
    ) -> Option<(Value, Option<bool>)> {
        let m = self.find(id).cloned()?;
        self.lend(main, services, || bind::hook_filter(&m, cb.0, &draft, answer, at))
    }

    fn fault_mod(&mut self, _main: &MainThread, id: &ModId, at: &str, what: &str) {
        if let Some(m) = self.find(id) {
            m.fault(crate::error::FaultKind::Threw, at, what);
        }
    }

    fn take_kept(&mut self, id: &ModId) -> Vec<(String, Result<api::Json, String>)> {
        match self.find(id).cloned() {
            Some(m) if !m.stopped.get() => bind::take_kept(&m),
            _ => Vec::new(),
        }
    }

    fn stopped(&self, id: &ModId) -> bool {
        self.find(id).is_none_or(|m| m.stopped.get())
    }

    fn deliver(&mut self, main: &MainThread, services: &mut Services, id: &ModId, kind: &str, args: &[Value]) {
        let Some(m) = self.find(id).cloned() else { return };
        self.lend(main, services, || {
            m.cx.update_stack_top();
            let mut js = Vec::with_capacity(args.len());
            for a in args {
                match bind::values::to_js_delivered(&m, a) {
                    Ok(v) => js.push(v),
                    Err(_) => {
                        m.cx.clear_exception();
                        return;
                    }
                }
            }
            bind::deliver(&m, kind, &js);
        });
    }

    fn caller_left_ns(&self, id: &ModId) -> i64 {
        self.find_live(id).map_or(0, |m| {
            let (frame_limit, cb_limit) =
                if m.system { (SYSTEM_FRAME_FAULT_NS, SYSTEM_CALLBACK_NS) } else { (MOD_FRAME_FAULT_NS, CALLBACK_NS) };
            let left = frame_limit - m.frame_ns.get();
            if left <= 0 { 0 } else { left.min(cb_limit) }
        })
    }

    fn export_call(&mut self, main: &MainThread, services: &mut Services, call: &ExportCall<'_>) -> ExportOutcome {
        let Some(callee) = self.find_live(call.callee).cloned() else { return ExportOutcome::NotRunning };
        let caller = self.find_live(call.caller).cloned();
        self.lend(main, services, || crate::export::call(&callee, caller.as_ref(), call))
    }

    fn settle_now(
        &mut self,
        main: &MainThread,
        services: &mut Services,
        id: &ModId,
        promise: u64,
        result: ApiResult<Value>,
    ) -> bool {
        let Some(m) = self.find_live(id).cloned() else { return false };
        self.lend(main, services, || {
            m.cx.update_stack_top();
            bind::settle_as(&m, promise, &Settled::Whole(result), true);
        });
        true
    }

    fn charge_ns(&mut self, id: &ModId, ns: i64) {
        if let Some(m) = self.find(id) {
            m.frame_ns.set(m.frame_ns.get() + ns);
        }
    }

    fn heap_charge(&self, id: &ModId, bytes: usize) -> Option<HeapCharge> {
        HeapCharge::take(self.find_live(id)?.cx.heap(), bytes)
    }

    fn workers(&mut self, main: &MainThread, services: &mut Services) {
        QuickJsHost::workers(self, main, services);
    }
}

impl Drop for QuickJsHost {
    fn drop(&mut self) {
        for m in self.running.drain(..) {
            Self::destroy(&m);
        }
    }
}
