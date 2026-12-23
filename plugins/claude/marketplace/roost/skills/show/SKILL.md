---
name: show
description: Show the person a finished file (report, picture, table, document) or a folder of pictures in the Files panel of roost. Not for source code, logs or intermediate files.
user-invocable: false
allowed-tools: Bash(roost-show *)
---

Run `roost-show FILE_OR_FOLDER...` with the finished files, as a command of its own: not in the background, not together with other commands. It prints `roost-show: <path>` for each path, which the panel reads; it changes nothing.

- Show the result, once, when it is finished: a report, a picture, a table, a document. A folder shows the pictures directly in it.
- Do not show source code, logs, or intermediate files.
- The panel lists pictures, Markdown, text, JSON, YAML, XML, CSV, TSV, HTML, PDF, office documents, Parquet, notebooks, video (MP4, MOV) and audio (MP3, WAV). It does not list other kinds, such as programs, scripts, archives or disk images.
- Put the result in the working directory or the job folder. The panel does not show hidden files or folders outside the working directory, the Claude config folder, or files outside the working directory in `~/Desktop`, `~/Documents`, `~/Downloads`, `~/Library` or a network volume.
- Name the file in your final reply too.
