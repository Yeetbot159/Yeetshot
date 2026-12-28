//! How long the compile's units take on this machine, for the time left: [`compile::seconds`](crate::compile::seconds)
//! has a fast PC's rates, and a console's one compiler takes 6 times as long over all (a first build on a Series S said 10
//! minutes left and took 59), a hot unit 22 times as long and a small C file no longer than there. So each kind of unit
//! has a pace of its own, a console's to begin with where the app builds on one (`LONGSHOT_CONSOLE`), and the units
//! compiled so far correct it.

use crate::plan::Kind;

/// The kinds that keep a pace of their own.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Class {
    /// A lifted unit.
    Lifted,
    /// A hot one.
    Hot,
    /// A cold one.
    Cold,
    /// C and C++.
    Source,
    /// Any unit an earlier build here timed: its expected time is that one's.
    Timed,
}

impl Class {
    const ALL: usize = 5;

    /// A unit's class.
    pub fn of(kind: Kind, timed: bool) -> Class {
        match kind {
            _ if timed => Class::Timed,
            Kind::LiftedIr => Class::Lifted,
            Kind::LiftedHotIr => Class::Hot,
            Kind::LiftedColdIr => Class::Cold,
            _ => Class::Source,
        }
    }
}

/// The compile's pace so far.
#[derive(Clone, Debug)]
pub struct Pace {
    console: bool,
    /// By class: the seconds its units took, and the seconds they were expected to.
    done: [(f64, f64); Class::ALL],
    /// How many expected seconds what was expected counts for against what was measured.
    trust: f64,
}

/// The console's link of the game before one was timed there, in seconds (104 to 384 on players' Series S).
pub const CONSOLE_LINK: f64 = 260.0;

impl Pace {
    /// `console`: the app builds on an Xbox.
    pub fn new(console: bool) -> Pace {
        Pace { console, done: [(0.0, 0.0); Class::ALL], trust: 1.0 }
    }

    /// As this process was started.
    pub fn from_env() -> Pace {
        Pace::new(std::env::var_os("LONGSHOT_CONSOLE").is_some_and(|v| !v.is_empty() && v != "0"))
    }

    /// Whether the app builds on an Xbox.
    pub fn console(&self) -> bool {
        self.console
    }

    /// A unit's expected time from a fast PC's (`seconds`; an earlier build's own for [`Class::Timed`]). The console's
    /// are one player's whole build on a Series S, one compiler at once: 3095 s where the PC's rates said 494.
    pub fn expected(&self, class: Class, seconds: f64) -> f64 {
        let console = match class {
            Class::Lifted => 11.0,
            Class::Hot => 24.0,
            Class::Cold => 4.0,
            Class::Source => 1.1,
            Class::Timed => 1.0,
        };
        if self.console { seconds * console } else { seconds }
    }

    /// The seconds the links after the compile take: a console's link of the game is minutes, where a PC's is seconds. `last`: the
    /// one timed there before. `needed`: a unit is compiled now, or the game was not linked since the last one was (a build
    /// stopped before its link ended has every object and says no unit is left: its link is still to come).
    pub fn link(&self, last: Option<f64>, needed: bool) -> f64 {
        if self.console && needed { last.unwrap_or(CONSOLE_LINK) } else { 0.0 }
    }

    /// The compile is expected to take this long in all: a fiftieth of it measured is trusted as much as what was expected.
    pub fn begin(&mut self, total: f64) {
        self.trust = (total * 0.02).max(1.0);
    }

    /// A unit was compiled.
    pub fn note(&mut self, class: Class, took: f64, expected: f64) {
        let d = &mut self.done[class as usize];
        d.0 += took;
        d.1 += expected;
    }

    /// How many times its expected time a unit still to compile takes: its class's so far, and all the units' while few of
    /// its class are done.
    pub fn factor(&self, class: Class) -> f64 {
        let (took, expected) = self.done.iter().fold((0.0, 0.0), |a, d| (a.0 + d.0, a.1 + d.1));
        let all = (took + self.trust) / (expected + self.trust);
        let d = self.done[class as usize];
        (d.0 + self.trust * all) / (d.1 + self.trust)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A build's units, a class's at a time as the longest-first order mixes them: (class, what a PC takes, how many)
    const UNITS: [(Class, f64, usize); 4] =
        [(Class::Lifted, 0.85, 150), (Class::Hot, 0.25, 120), (Class::Cold, 1.7, 110), (Class::Source, 0.6, 240)];

    /// What is said at the start and each tenth of the way, against what is left, for a machine that takes `real` of a class
    fn said(mut p: Pace, real: impl Fn(Class) -> f64) -> Vec<(f64, f64)> {
        let mut units: Vec<(Class, f64, f64)> = UNITS
            .iter()
            .flat_map(|&(c, s, n)| (0..n).map(move |i| (c, s, (i as f64 + 0.5) / n as f64)))
            .map(|(c, s, at)| (c, p.expected(c, s), at))
            .collect();
        units.sort_by(|a, b| a.2.total_cmp(&b.2));
        let took: Vec<f64> = units.iter().map(|u| u.1 / p.expected(u.0, 1.0) * real(u.0)).collect();
        p.begin(units.iter().map(|u| u.1).sum());
        let mut out = Vec::new();
        for i in 0..units.len() {
            if i % (units.len() / 10) == 0 {
                let left: f64 = units[i..].iter().map(|u| u.1 * p.factor(u.0)).sum();
                out.push((left, took[i..].iter().sum()));
            }
            p.note(units[i].0, took[i], units[i].1);
        }
        out
    }

    fn console(c: Class) -> f64 {
        Pace::new(true).expected(c, 1.0)
    }

    #[test]
    fn a_console_s_first_build_is_not_said_to_take_a_pc_s_time() {
        let pc: f64 = UNITS.iter().map(|&(_, s, n)| s * n as f64).sum();
        let v = said(Pace::new(true), console);
        assert!(v[0].0 > 5.0 * pc, "{} s said where a PC takes {pc}", v[0].0);
        assert!(v.iter().all(|&(left, real)| (left - real).abs() < 0.05 * real + 1.0), "{v:?}");
    }

    #[test]
    fn the_units_compiled_correct_what_was_expected() {
        // (a console 1.7 times as slow, one 0.6 times, and a PC no build ran on before that is as slow as a console)
        for (p, real) in [
            (Pace::new(true), Box::new(|c| console(c) * 1.7) as Box<dyn Fn(Class) -> f64>),
            (Pace::new(true), Box::new(|c| console(c) * 0.6)),
            (Pace::new(false), Box::new(console)),
        ] {
            let v = said(p, real);
            assert!((v[0].0 - v[0].1).abs() > 0.3 * v[0].1, "nothing to correct: {v:?}");
            assert!(v[3..].iter().all(|&(left, real)| (left - real).abs() < 0.25 * real), "{v:?}");
        }
    }

    #[test]
    fn a_console_s_link_is_still_to_come_when_every_unit_is_compiled() {
        let console = Pace::new(true);
        assert_eq!((console.link(None, true), console.link(Some(384.0), true)), (CONSOLE_LINK, 384.0));
        assert_eq!(console.link(Some(384.0), false), 0.0, "linked already");
        assert_eq!(Pace::new(false).link(Some(9.0), true), 0.0, "a PC's: the forecast's own seconds for it");
    }

    #[test]
    fn nothing_compiled_yet_is_as_expected() {
        let mut p = Pace::new(false);
        p.begin(500.0);
        assert_eq!((p.factor(Class::Hot), p.expected(Class::Hot, 2.0)), (1.0, 2.0));
        assert_eq!(Class::of(Kind::LiftedHotIr, true), Class::Timed);
        assert_eq!(Class::of(Kind::Tree, false), Class::Source);
    }
}
