{
  lib,
  stdenv,
  pkg-config,
  wrapGAppsHook3,
  gtk3,
  libsoup_3,
  webkitgtk_4_1,
  glib-networking,
  gsettings-desktop-schemas,
  gst_all_1,
}:

stdenv.mkDerivation {
  pname = "monivo";
  version = "1.1.0";

  src = lib.cleanSource ./.;

  nativeBuildInputs = [ pkg-config wrapGAppsHook3 ];

  buildInputs = [
    gtk3
    libsoup_3
    webkitgtk_4_1
    glib-networking
    gsettings-desktop-schemas
  ] ++ (with gst_all_1; [
    gstreamer
    gst-plugins-base
    gst-plugins-good
    gst-plugins-bad
    gst-plugins-ugly
    gst-libav
  ]);

  makeFlags = [ "PREFIX=${placeholder "out"}" ];

  meta = {
    description = "Minimal privacy-focused WebKitGTK browser";
    homepage = "https://github.com/sakihanii/monivo-browser";
    platforms = lib.platforms.linux;
    mainProgram = "monivo";
  };
}
