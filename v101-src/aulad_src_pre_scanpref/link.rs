//! Where our packets go: the cable (feature report, with a reply) or, without it, the 2.4G tunnel (one-way).

use crate::dongle::Tunnel;
use crate::hid::{pk, Wired};
use std::io;
use std::thread::sleep;
use std::time::{Duration, Instant};

pub enum Link<'a> {
    Cable(&'a Wired),
    Radio(&'a mut Tunnel),
}

impl Link<'_> {
    /// which connection this is: 0 = radio, else the cable's open count
    pub fn epoch(&self) -> u64 {
        match self {
            Link::Cable(w) => w.epoch,
            Link::Radio(_) => 0,
        }
    }

    pub fn radio(&self) -> bool {
        matches!(self, Link::Radio(_))
    }

    /// send a 64-byte packet; over the cable wait (up to 250 ms, 4 tries) for the reply carrying `tag` at bytes
    /// 8..10. Ok(None): no such reply (older firmware). Over the radio: Ok(Some(zeros)) once written.
    pub fn cmd(&mut self, p: &[u8; 64], tag: &[u8; 2]) -> io::Result<Option<[u8; 64]>> {
        match self {
            Link::Radio(t) => {
                let _ = t.send(p)?;
                Ok(Some([0u8; 64]))
            }
            Link::Cable(w) => {
                for _ in 0..4 {
                    w.set(p)?;
                    let end = Instant::now() + Duration::from_millis(250);
                    while Instant::now() < end {
                        let r = w.get()?;
                        if r[1] == p[1] && &r[8..10] == tag {
                            return Ok(Some(r));
                        }
                        sleep(Duration::from_millis(3));
                    }
                }
                Ok(None)
            }
        }
    }

    /// leave a harmless packet behind on the cable (a re-run of the last feature report must not repeat a command)
    pub fn park(&mut self) -> io::Result<()> {
        if let Link::Cable(w) = self {
            w.set(&pk(&[0x04, 0xE9]))?;
            w.get()?;
        }
        Ok(())
    }
}
