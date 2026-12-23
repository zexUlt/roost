---
name: show
description: Show the person a finished file (report, picture, table, document) or a folder of pictures in the Files panel of roost. Not for source code, logs or intermediate files.
user-invocable: false
allowed-tools: Bash(roost-show *)
---

Run `roost-show FILE_OR_FOLDER...` with the finished files. It prints the path of each file it showed; it changes nothing.

- Show the result, once, when it is finished: a report, a picture, a table, a document. A folder shows the pictures directly in it.
- Do not show source code, logs, or intermediate files.
- Put the result in the working directory or the job folder: the panel does not show a file outside the working directory from `~/Desktop`, `~/Documents`, `~/Downloads`, `~/Library` or a network volume.
- Name the file in your final reply too.
