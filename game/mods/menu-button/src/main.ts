// A button on the game's pause menu that opens the Longshot menu (the Insert menu).
import { pauseMenu } from "longshot/game";
import { t } from "longshot/i18n";
import settings, { changed } from "longshot/settings";
import { changed as menuChanged, open } from "longshot/settings-host";

let label = t("YeetShot Options");
const button = pauseMenu.addButton({ label });
button.pressed.on(() => open());
// (Debug's Developer page: the button hidden or shown, at once)
const show = () => button.setVisible(settings.get("pause_menu_button") === true);
show();
changed.on("pause_menu_button", show);
// (the player's change of Menu language: a setting's, which `changed` says)
menuChanged.on(() => {
  const now = t("YeetShot Options");
  if (now !== label) button.setLabel((label = now));
});
