# diskitude-blood

A live sunburst of what fills a disk, written in [Blood](https://github.com/anomalyco/blood). It is the sibling of [diskitude-rune](https://github.com/NeuralNomadsAI/diskitude-rune), both inspired by Evan Wallace's original [Diskitude](https://madebyevan.com/diskitude/).

- Reads the NTFS file table (`$MFT`) directly on Windows, and lists folders in parallel everywhere else (ReFS, FAT, network, accounts without administrator rights, macOS, Linux)
- Draws while it scans, then follows changes live
- Click a folder to enter it, the center or Backspace to go up, right-click to open, reveal, copy the path or move to the trash
- Updates itself from GitHub releases

On Linux, dropping a folder on the window and the mouse's Back button do not work: Blood's toolkit does not offer them yet.

## Build

Needs [Blood](https://github.com/anomalyco/blood) 0.0.28 and what its `ui` package asks for on your system; `.github/workflows/build.yml` lists every step.

```
pwsh scripts/build-windows.ps1
bash scripts/build-linux.sh
bash scripts/build-macos.sh
```

`blood test src` runs the tests. `src/bench.blood` times a scan without a window, and `src/tour.blood` plays clicks and keys into an off-screen window and saves a picture.

## License

MIT
