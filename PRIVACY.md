# DiskTree privacy policy

Last updated: 1 January 2027

DiskTree is made by Siddharth Paul. This policy covers the DiskTree app for Windows, from the Microsoft Store or from GitHub.

**In short:** DiskTree works on your PC. It has no account, no ads, no analytics and no tracking, and the developer receives nothing about you or your files.

## What DiskTree reads

To show where your space goes, DiskTree reads:

- names, folders, sizes and dates of files on the drives or folders you choose to scan
- the contents of files only when you start a duplicate search, to tell whether two files are really the same
- small command files (such as the ones npm creates), to tell which commands would stop working if you removed a folder
- which apps are installed, your drives' free space and health, and your PC's memory, processor and graphics card (to suggest an AI model that fits)

All of this stays on your PC.

## What DiskTree saves

On your PC only: snapshots of file names and sizes, each drive's free space over time, a list of the clean-ups you did (so you can undo them), your settings and widgets, and the AI model if you download one. Questions to the built-in AI are not saved.

Uninstalling the Microsoft Store version removes this data. For the version from GitHub, also delete `%LOCALAPPDATA%\DiskTree` and `%LOCALAPPDATA%\com.disktree.app`.

## When DiskTree uses the internet

- **Update check** (GitHub version only): asks GitHub whether a newer version exists.
- **Built-in AI** (only if you choose to download it): downloads the AI runtime from GitHub and the model from Hugging Face. After that it runs on your PC, and your questions and file names are not sent anywhere.
- **Links you click**, such as a download page or a problem report, open in your browser.

As with any website, GitHub and Hugging Face can see your IP address when your PC contacts them. Their own privacy policies apply.

## If you connect another AI app

DiskTree can answer questions from an AI app you already use, such as Claude. This is off until you set it up. Once connected, what that app asks DiskTree for (such as folder names, file names and sizes) goes to that app, and its maker's privacy policy applies. This connection is read-only: the AI app can't remove or change files through DiskTree.

## Children

DiskTree is a general utility. It doesn't knowingly collect information from anyone, including children.

## Changes and contact

Changes to this policy are published on this page. For questions, open an issue at <https://github.com/siddharthpaul2005/DiskTree/issues>. Issues are public, so please leave out anything private.
