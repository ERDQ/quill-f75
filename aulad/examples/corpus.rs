// type a corpus through the engine; print lines that differ
fn main() {
    let a: Vec<String> = std::env::args().collect();
    let asciify = a.get(1).map(|s| s == "tr").unwrap_or(false);
    let (mut ok, mut n) = (0, 0);
    for l in std::io::stdin().lines() {
        let want = l.unwrap() + " ";
        let typed: String = if asciify { want.chars().map(|c| match c { 'â' => 'a', _ => aulad::trfix::deasc::asciify(c).unwrap_or(c) }).collect() } else { want.clone() };
        let want = want.replace('â', "a");
        let got = aulad::trfix::engine::simulate(&typed);
        n += 1;
        if got == want { ok += 1 } else { println!("want {want}\n got {got}") }
    }
    println!("{ok}/{n} exact");
}
