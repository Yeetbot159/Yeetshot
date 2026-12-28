//! The finish's assets, over the build-assets crate ([`build_assets::Finish`]), reading the game's files the way the
//! game reads them: through the romfs index the read stage staged beside them (the player's .nup), or the romfs
//! folder linked in the game folder (an unpacked dump).

use crate::stages::{AssetPlaces, Assets};
use build_assets::romfs::{Folder, Romfs};
use build_core::report::Reporter;
use build_core::{Error, Result};
use game_files::romfs::{INDEX_FILE, Index};
use std::path::Path;

/// Make the Steam banner in an existing game folder, without rebuilding the game.
pub fn hero_in_game(game: &Path, r: &Reporter) -> Result<()> {
    if game
        .join(build_assets::hero::HERO_FILE)
        .try_exists()
        .map_err(|e| Error::io(game.join(build_assets::hero::HERO_FILE), e))?
    {
        return Ok(());
    }
    // (a .nup install reads through the index the build staged into the game's data folder; an unpacked dump
    //  links its romfs folder, and that is the fallback)
    let idx = build_core::game_layout::data(game).join(INDEX_FILE);
    let romfs: Box<dyn Romfs> =
        if idx.is_file() { Box::new(indexed(&idx)?) } else { Box::new(Folder::new(&game.join("romfs"))?) };
    let where_the_movie_would_be =
        if idx.is_file() { idx.display().to_string() } else { game.join("romfs").display().to_string() };
    if build_assets::hero::recipe_in(romfs.as_ref()).is_none() {
        let movies = build_assets::hero::RECIPES.iter().map(|(_, recipe)| recipe.0).collect::<Vec<_>>().join(", ");
        return Err(Error::player(
            "romfs_incomplete",
            format!("{where_the_movie_would_be} has no banner movie (expected {movies})."),
        ));
    }
    build_assets::Finish::new(romfs.as_ref(), game, Path::new(""), Path::new(""), 1).hero(r)
}

/// The romfs of a game built from a .nup: its index.
struct Indexed {
    index: Index,
    /// What every file's fingerprint starts with: the index's own header (it names the .nup by its size and its
    /// head's hash), so a file is known by the .nup it is in and its place there.
    identity: String,
}

impl Romfs for Indexed {
    fn files(&self) -> Result<Vec<String>> {
        Ok(self.index.entries().iter().map(|e| e.name.clone()).collect())
    }

    fn read(&self, rel: &str) -> Result<Vec<u8>> {
        self.index.read(rel)
    }

    fn fingerprint(&self, rel: &str) -> Result<String> {
        let e = self.index.find(rel).ok_or_else(|| Error::format("romfs", format!("no file {rel}")))?;
        Ok(format!("{} {} {} {} {}", self.identity, e.offset, e.size, e.stored, e.codec))
    }

    fn has(&self, rel: &str) -> bool {
        self.index.find(rel).is_some()
    }
}

/// What the assets are, by their place in the game folder (a file, or a folder of them): what a finish puts there from
/// the assets' folder ([`stages::AssetPlaces::into`]), and takes away when it is made no more.
pub const MADE: [&str; 5] =
    ["texts", "prompts", build_assets::census::FILE, build_assets::pipelines::SHIPPED, build_assets::icon::WINDOW_ICON];

/// A staged index, with the identity every file's fingerprint starts with.
fn indexed(idx: &Path) -> Result<Indexed> {
    let head = std::fs::read(idx).map_err(|e| Error::io(idx, e))?;
    let identity = build_core::key::sha1_hex(&head[..head.len().min(0x40)]);
    Ok(Indexed { index: Index::open(idx)?, identity })
}

/// The game's romfs: the staged index, else the dump's own folder or its link in the game folder.
fn open(at: &AssetPlaces<'_>) -> Result<Box<dyn Romfs>> {
    let idx = at.into.join(INDEX_FILE);
    if idx.is_file() {
        return Ok(Box::new(indexed(&idx)?));
    }
    Ok(Box::new(Folder::new(&at.romfs.map_or_else(|| at.out.join("romfs"), Path::to_path_buf))?))
}

fn with<T>(at: &AssetPlaces<'_>, f: impl FnOnce(&build_assets::Finish<'_>) -> Result<T>) -> Result<T> {
    let romfs = open(at)?;
    let finish = build_assets::Finish::new(romfs.as_ref(), at.into, at.work, at.root, at.jobs);
    f(&finish)
}

/// The builder's assets ([`build_assets`]).
#[derive(Clone, Copy, Debug, Default)]
pub struct FinishAssets;

impl Assets for FinishAssets {
    fn texts(&self, at: &AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        with(at, |f| f.texts(r))
    }

    fn prompts(&self, at: &AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        with(at, |f| f.prompts(r))
    }

    fn shader_list(&self, at: &AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        with(at, |f| f.shader_list(r))
    }

    fn pipelines(&self, at: &AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        // (no game file read: the tools' lists alone)
        let none = build_assets::romfs::Folder::empty();
        build_assets::Finish::new(&none, at.into, at.work, at.root, at.jobs).pipelines(r)
    }

    fn game_banner(&self, at: &AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        // (the player's own game folder, not the finish's staging: the launcher looks for the banner beside the
        //  executable, and a build that fails after this keeps the banner it already has)
        let romfs = open(at)?;
        build_assets::Finish::new(romfs.as_ref(), at.out, at.work, at.root, at.jobs).hero(r)
    }

    fn window_icon(&self, at: &AssetPlaces<'_>, _: &Reporter) -> Result<()> {
        let (_, icon) = crate::read::title_of(at.into, at.out);
        let none = build_assets::romfs::Folder::empty();
        build_assets::Finish::new(&none, at.into, at.work, at.root, at.jobs).window_icon(icon.as_deref())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn reporter() -> Reporter {
        Reporter::to(build_core::report::Format::Text, Box::new(Vec::new()))
    }

    #[test]
    fn steam_art_leaves_an_existing_file_without_opening_romfs() {
        let game = crate::scratch("steam-art-existing");
        let bytes = build_assets::raster::Image::new(1920, 620, 4, &[1, 2, 3, 255]).png();
        let hero = game.join(build_assets::hero::HERO_FILE);
        std::fs::write(&hero, &bytes).unwrap();
        hero_in_game(&game, &reporter()).unwrap();
        assert_eq!(std::fs::read(&hero).unwrap(), bytes);
        std::fs::write(&hero, b"the player's file").unwrap();
        hero_in_game(&game, &reporter()).unwrap();
        assert_eq!(std::fs::read(&hero).unwrap(), b"the player's file");
        std::fs::remove_dir_all(game).unwrap();
    }

    /// `LONGSHOT_HERO_ROMFS=<romfs> cargo test -p build-driver steam_art_from_a_real_dump_is_kept_without_decoding`.
    /// No dump is copied: the game's romfs is a link, and the generated banner stays in test-scratch.
    #[cfg(any(unix, windows))]
    #[test]
    fn steam_art_from_a_real_dump_is_kept_without_decoding() {
        let Some(romfs) = std::env::var_os("LONGSHOT_HERO_ROMFS") else { return };
        let romfs = std::fs::canonicalize(romfs).unwrap();
        let game = crate::scratch("steam-art-real-dump");
        let link = game.join("romfs");
        #[cfg(unix)]
        std::os::unix::fs::symlink(&romfs, &link).unwrap();
        #[cfg(windows)]
        std::os::windows::fs::symlink_dir(&romfs, &link).unwrap();
        hero_in_game(&game, &reporter()).unwrap();
        let hero = game.join(build_assets::hero::HERO_FILE);
        let bytes = std::fs::read(&hero).unwrap();
        assert!(build_assets::hero::whole_hero(&bytes));
        // No romfs remains to open or decode: the second Add to Steam must still succeed for free.
        #[cfg(unix)]
        std::fs::remove_file(&link).unwrap();
        #[cfg(windows)]
        std::fs::remove_dir(&link).unwrap();
        hero_in_game(&game, &reporter()).unwrap();
        assert_eq!(std::fs::read(&hero).unwrap(), bytes);
        std::fs::remove_dir_all(game).unwrap();
    }

    #[test]
    fn steam_art_names_the_missing_movie() {
        let game = crate::scratch("steam-art-no-movie");
        std::fs::create_dir(game.join("romfs")).unwrap();
        let error = hero_in_game(&game, &reporter()).unwrap_err();
        assert_eq!(error.code(), "romfs_incomplete");
        assert!(error.to_string().contains(build_assets::hero::RECIPES[0].1.0), "{error}");
        assert!(!game.join(build_assets::hero::HERO_FILE).exists());
        std::fs::remove_dir_all(game).unwrap();
    }

    #[test]
    fn steam_art_requires_the_game_folders_romfs() {
        let game = crate::scratch("steam-art-no-romfs");
        let error = hero_in_game(&game, &reporter()).unwrap_err();
        assert_eq!(error.code(), "no_romfs");
        assert!(error.to_string().contains(&game.join("romfs").display().to_string()), "{error}");
        assert!(!game.join(build_assets::hero::HERO_FILE).exists());
        std::fs::remove_dir_all(game).unwrap();
    }
}
