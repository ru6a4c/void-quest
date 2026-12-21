# void

beat saber mod for quest. hides the environment so you play in empty black space. notes, walls, sabers and hud stay.

it also loads custom platforms converted from pc.

made for beat saber 1.40.8 on quest.

## install

download `void.qmod` from [releases](../../releases) and add it in modsbeforefriday with upload files.

settings are in mod settings, the void button in the main menu, and the void tab at song select.

## settings

- **void**: on/off
- **hide song / menu environment**
- **distance fog**: notes fade in from the dark instead of popping in
- **pulse**: the void glows a little on big light flashes
- **platform**: pick a converted platform, loads next song
- **platform quality**: low / medium / high / ultra, see below
- **flat platform shading**: draws platform materials unlit so they keep their colors. turn off if a platform looks flat
- **light bounce on platform**: tints platform surfaces with whatever lights are on so they react to the song. 0 turns it off
- **game bloom in songs**: turns on the game's glow effect during songs, same as replay renders use. looks way better, costs a lot of fps
- **anti-aliasing in songs**: smooths edges and keeps thin far away lights from flickering out. 4x is a good middle
- **platform light brightness**
- **platform triangle limit**: big platforms get trimmed to fit. picking a quality sets this
- **competitive / show**: presets

## platforms

pc platforms (`.plat`) have to be converted first.

on windows, unzip `void-converter.zip` and drag `.plat` files onto `convert platforms.bat`. first run sets itself up, you just need python 3 installed. then upload the `.qplat` files with modsbeforefriday and restart the game.
now we also have linux <3

on linux (or mac), run `./convert-platforms.sh file.plat ...`, or with no arguments to convert every `.plat` next to it. same deal, needs python 3.

or run it yourself:

```
pip install UnityPy numpy pyfqmr scipy
python plat2qplat.py input.plat [output.qplat] [--budget 100000] [--max-texture 512]
```

works: meshes, textures, tube lights, track rings, particles, mirrors, song event triggers (things turning on and off with the lights), animations, characters with skeletons (dancing etc), probuilder shapes, the default floor and highway if the platform keeps them.

not yet: skyboxes, spectrograms, custom shader effects, particle sub emitters / noise / trails, animated materials.

pc only sky and raymarching shaders get skipped, those platforms can't come to quest.

platforms converted with older versions still load, but need reconverting to get the new stuff.

### quality

| | triangles | particles | reflections | animation | light bounce |
| --- | --- | --- | --- | --- | --- |
| low | 60k | off | off | 32 bones/parts | off |
| medium | 100k | 35% | lights only | 128 | on |
| high | 150k | 70%, fading | full | 512 | on |
| ultra | 300k | all, fading | full | everything | on |

reflections are fake: a dimmed upside down copy of the platform under the mirror, same trick the game uses on quest. so they show the platform, not notes or sabers. if a platform is too heavy for full reflections on high it drops to lights only.

animations that don't fit the limit stay still instead of half moving, so a character either dances fully or not at all.

only share converted platforms if the original creator is cool with it.

## building

needs qpm, android ndk r27c, cmake and ninja.

```
qpm restore
cmake -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_ANDROID_NDK=<ndk> -B build
cmake --build build
qpm qmod zip
```

## credits

environment hiding started from narze's [passthrough mod](https://github.com/narze/beatsaber-quest-passthrough-mod).
