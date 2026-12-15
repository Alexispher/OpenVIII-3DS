# OpenVIII-3DS

An experimental native Final Fantasy VIII port for Nintendo 3DS, powered by PocketPort Anything (PPA) and based on OpenVIII.

## Current progress

- Native ARM11 executable
- Game archive reader
- Startup logos and main menu
- Opening cinematic playback
- Balamb Garden infirmary background
- Experimental character geometry and skeletal rendering
- Initial field script interpreter

## Status

Early work in progress. Not playable yet.
Tested on Azahar. Physical hardware support remains unverified.

Character rendering, textures, animations, field scripting, audio and gameplay require further development.

## Building

Requires devkitPro, devkitARM, libctru, Citro2D and Citro3D.

Run `make` from the project directory after installing the required dependencies and preparing the necessary local resources.

Game assets are not included. Users must provide their own legally obtained game files.

## Credits

- Alexispher - Project development
- OpenVIII contributors - Original engine and format research
- PocketPort Anything - Native porting framework
- Square Enix - Original game

AI-assisted development.

## References

- https://github.com/MaKiPL/OpenVIII-monogame
- https://github.com/Alexispher/pocketport-anything

Third-party licenses are preserved in the vendor directory.

This is an unofficial fan project.
