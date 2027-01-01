# Microsoft Store listing for DiskTree

Copy each block into Partner Center. Nothing here is published automatically.

## Store listings > Description

See what's filling up your PC, and find out what would break before you delete it.

Optional downloads: the built-in AI needs an extra download of about 1.3 to 5 GB, which you start yourself. Everything else works without it. Answers from the AI are generated live by a small model and can be wrong; use "Report a bad answer" on the Ask page to tell us about a problem.

DiskTree scans a drive or folder and shows where the space goes in plain words and clear pictures. Before you remove anything, it tells you what would stop working and how to get it back. Cleaned-up items go to the Recycle Bin, and you can undo a clean-up from the Activity page.

SEE WHERE SPACE GOES
Scan a drive, a folder or the whole PC. Explore it as a chart, or open the Atlas and move through your folders on a map.

CLEAN UP WITHOUT SURPRISES
DiskTree finds caches, build output, leftovers from uninstalled apps and old downloads, says how safe each one is, and warns you when removing something breaks an app or a command.

FIND DUPLICATES
Finds files that are really identical by comparing what's inside them.

KEEP AN EYE ON YOUR DRIVES
See how fast each drive is filling, check disk health, and put small widgets on your desktop.

ASK IN YOUR OWN WORDS
Download the optional AI and ask "Why is my drive so full?". It runs on your PC and can't delete anything. You can also connect an AI app you already use, such as Claude; that connection only reads.

PRIVATE BY DESIGN
No account, no ads, no tracking. Your file names stay on your PC unless you choose to connect another AI app.

## Store listings > Product features (one per box)

- See what takes up space on any drive or folder
- Know what would break before you remove something
- Undo clean-ups from the Recycle Bin
- Find files that are really identical
- Explore your folders on an interactive map
- See when a drive will be full
- Check disk health and temperature
- Desktop widgets for drives, folders and more
- Optional AI that runs on your own PC
- No account, no ads, no tracking

## Store listings > Short description

See what's filling up your PC, and what would break before you delete it.

## Store listings > Search terms (up to 7)

disk space, storage, disk cleanup, large files, duplicate files, free up space, disk analyzer

## Store listings > Copyright

Copyright (c) 2026 Siddharth Paul. MIT License.

## Properties

- Category: Utilities & tools
- Does it access, collect or transmit personal information: Yes
- Privacy policy URL: https://github.com/siddharthpaul2005/DiskTree/blob/main/PRIVACY.md
- Website: https://github.com/siddharthpaul2005/DiskTree
- Support contact: https://github.com/siddharthpaul2005/DiskTree/issues
- If asked about generative AI: yes, the app generates AI content live (optional, runs on the user's PC)

## Submission options > Restricted capabilities

runFullTrust:

DiskTree is a Win32 desktop app (Tauri and C++). It needs full trust to read file names and sizes on the drives the user chooses to scan, to move items to the Recycle Bin when the user confirms, and to run its bundled scanning engine (disktree-engine.exe), which only listens on this PC.

allowElevation:

Some Windows folders can only be read by an administrator. DiskTree starts without administrator rights. If the user clicks "Restart as administrator", Windows shows its usual permission prompt and DiskTree restarts with those rights, so the scan can include those folders. The app works without it.

## Submission options > Notes for certification

DiskTree needs no account or sign-in.

To test:
1. On Home, click "Scan C:" or type a folder path and click "Scan folder".
2. Overview shows the results. Explore and Atlas show the same data as pictures.
3. Clean up lists suggestions. Nothing is removed until you tick items and confirm. Items go to the Recycle Bin and can be restored from Activity.
4. Widgets are under More tools > Widgets. With a widget open, closing the window keeps DiskTree in the notification area; right-click its icon and choose Quit to stop it.

Generative AI (optional): the Ask DiskTree page offers to download the llama.cpp runtime from its official GitHub releases and an open Qwen3 model from Hugging Face (about 1.3 to 5 GB). Each download is checked against a fixed SHA-256 value. The model runs on the PC in a separate process and can only read DiskTree's results. Users can report a bad answer with the "Report a bad answer" link below the chat.
