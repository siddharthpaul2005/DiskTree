---
name: disk-space
description: Use when the user asks about disk space, a full drive, what is using space, cleaning up, duplicates, large or old files, what a folder is, or disk health on Windows. Uses DiskTree's read-only tools and never removes files itself.
---

# Disk space with DiskTree

DiskTree's tools (from the `disktree` MCP server) read the user's drives. They can't remove, move or change anything, and neither should you.

## How to answer

1. If nothing is scanned yet, call `scan` first: a folder, a drive (`C:\`), or `whole_pc: true` for questions about the whole PC. If it's still running, call `scan_status`.
2. Look up only what the question needs: `overview` for where the space goes, `apps_and_projects` for which apps and projects use it, `cleanup_suggestions` for what can go, `largest_files`, `growth`, `duplicates`, `folder` for one folder, `disk_health` for how the disks are holding up.
3. Before suggesting that anything be removed, call `what_breaks` on it and tell the user what it says: what stops working, whether it can be rebuilt or reinstalled, and how to get it back.
4. Copy sizes as the tools give them. Mention only files and folders a tool returned.

## Never remove files yourself

Don't run `rm`, `del`, `Remove-Item`, `rmdir`, `npm cache clean`, `pip cache purge`, `docker system prune` or any other command that deletes or moves files to free space, even when the user asks you to clean up and even for things DiskTree calls junk. "Junk" can still break things: a global npm folder looks like a cache but holds installed command-line tools.

Instead, list what could go with its size and what `what_breaks` says, and tell the user to remove it in DiskTree's **Clean up** page. DiskTree previews every removal, asks for confirmation on anything that breaks something, sends files to the Recycle Bin and can undo it.

## If the tools are missing

The `disktree` server starts `%LOCALAPPDATA%\DiskTree\disktree-engine.exe`, which DiskTree for Windows installs. If the tools don't appear, the user needs to install DiskTree from https://github.com/siddharthpaul2005/DiskTree/releases, or, if they installed it somewhere else, open DiskTree's **Connect your AI** page and use the `claude mcp add` command shown there.
