//! Where the banner is published, at the driver's own end: the game folder the launcher reads, never the finish's
//! staging folder, and a banner already there is never touched.

use build_assets::raster::Image;
use build_core::report::{Format, Reporter};
use build_driver::assets::{FinishAssets, hero_in_game};
use build_driver::stages::{AssetPlaces, Assets};
use std::path::{Path, PathBuf};

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("banner-{name}"));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn reporter() -> Reporter {
    Reporter::to(Format::Text, Box::new(Vec::new()))
}

#[test]
fn the_banner_is_published_in_the_game_folder_and_never_in_the_staging_one() {
    let d = scratch("where");
    let out = d.join("game");
    let into = d.join("finish");
    let work = d.join("work");
    std::fs::create_dir_all(out.join("romfs/Event/Movie")).unwrap();
    std::fs::create_dir_all(&into).unwrap();
    std::fs::create_dir_all(&work).unwrap();
    // (a file at the recipe's movie name: a step reading the game folder's romfs finds it and fails on its content;
    //  one reading the staging folder finds no movie at all and says so instead of failing)
    std::fs::write(out.join("romfs/Event/Movie/Dm_StaffCredit_0005.webm"), b"not a webm").unwrap();
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
    let at = AssetPlaces { out: &out, romfs: None, into: &into, work: &work, root: &root, jobs: 1 };

    // a whole banner already in the game folder: it is the player's, and the step leaves it exactly as it is
    let whole = Image::new(1920, 620, 4, &[7, 7, 7, 255]).png();
    std::fs::write(out.join("longshot_hero.png"), &whole).unwrap();
    FinishAssets.game_banner(&at, &reporter()).unwrap();
    assert_eq!(std::fs::read(out.join("longshot_hero.png")).unwrap(), whole, "the player's banner is untouched");
    assert!(!into.join("longshot_hero.png").exists(), "and the staging folder never holds one");

    // without one the step reads that movie and fails on it, and still publishes nothing anywhere
    std::fs::remove_file(out.join("longshot_hero.png")).unwrap();
    let err = FinishAssets.game_banner(&at, &reporter()).unwrap_err();
    assert!(format!("{err}").contains("the movie"), "the fault names the movie: {err}");
    assert!(!out.join("longshot_hero.png").exists() && !into.join("longshot_hero.png").exists());

    // the Xbox: the game folder's romfs is not the one built from, and the step reads the one it is given
    let other = d.join("romfs-optimised");
    std::fs::rename(out.join("romfs"), &other).unwrap();
    std::fs::create_dir_all(out.join("romfs")).unwrap();
    let at = AssetPlaces { romfs: Some(&other), ..at };
    let err = FinishAssets.game_banner(&at, &reporter()).unwrap_err();
    assert!(format!("{err}").contains("the movie"), "read from the folder given: {err}");
}

#[test]
fn a_nup_game_reads_through_its_index_not_a_missing_romfs_folder() {
    let game = scratch("nup-index");
    std::fs::create_dir_all(game.join("data")).unwrap();
    std::fs::write(game.join("data/image.bin"), b"").unwrap(); // (an organized game: its files are under data/)
    std::fs::write(game.join("data/longshot_romfs.idx"), b"not an index").unwrap();
    let err = hero_in_game(&game, &reporter()).unwrap_err().to_string();
    assert!(err.contains("longshot_romfs.idx"), "the command must try the .nup index first, said: {err}");
    assert!(!game.join("romfs").exists(), "there is no folder to fall back to");
}
