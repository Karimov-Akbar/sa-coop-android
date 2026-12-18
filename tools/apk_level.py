"""What a mod needs of the APK around it: the loader, the game's patched files, AML, the launcher with its launch.ini.

The phone's launcher puts a newer libcoop.so in by itself, the rest comes only with an APK. Raise the number when the mod
starts to need something new of them: the launchers of older APKs then tell of the new version and do not put it in.
Read by tools/build_launcher.py (the APK's own level) and tools/mod_list.py (what the mod asks for)."""
APK_LEVEL = 1
