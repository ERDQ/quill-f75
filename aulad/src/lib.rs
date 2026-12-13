//! aulad as a library: the keyboard protocol, the daemon and its client, shared by the `aulad` command line tool
//! and the `quill` settings window. Every packet that reaches the keyboard goes through `hid::Wired::set`, which
//! only lets the Quill commands listed in `hid::ALLOWED` through and refuses everything while firmware is flashed.

pub mod client;
pub mod daemon;
pub mod dongle;
pub mod extras;
pub mod hid;
pub mod link;
pub mod music;
pub mod ops;
pub mod prefs;
pub mod trfix;
pub mod proto;
