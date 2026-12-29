Stuttometer（勝手に！）日本語版
==================================================
(English follows the Japanese text.)

このアプリは、Windows 標準の記録機能を使って、ゲームがカクついたり音が途切れたりした時に PC で何が起きていたかを保存します。
Claude などの AI に、ゲームがカクつく原因を分析してもらうための情報をファイルに出力するためのアプリです。

・アプリを利用するには、以下の配布ページからダウンロードしてください。
https://hanzoh-games.itch.io/stuttometer-jp
・アプリの使い方は「配布する文書\使い方.txt」に説明されています。


■ 元のアプリ

名称: Stuttometer 0.16.2
作者: xdr0p
https://github.com/xdr0p/stuttometer

・日本語版は元の作者が公開している物ではありません。
・日本語版のバグ報告や要望は、配布ページのコメント欄に書いてください。元の作者には連絡しないでください。


■ 使用条件

・このアプリは GNU General Public License Version 3(GPL-3.0)で公開されています。このライセンスのもとで改変や再配布ができます。全文は「LICENSE」にあります。
・元のアプリに対する変更点は「配布する文書\使用条件\元のアプリからの変更点.txt」に記載されています。
・保証はありません。このアプリを使った結果起きたことについて、作者は一切の責任を負いません。


■ フォルダの中身

・source: アプリのソースコード
・配布する文書: アプリと一緒に配布する文書
・tools: 配布用 zip ファイルの作成・確認用ツール

・「source」フォルダ内の README.md、AGENTS.md、および .github フォルダは、元のアプリのファイルそのままです。


■ ソースコードからアプリを作成する方法

必要な物
・Windows 10 または 11(64ビット)
・Visual Studio 2022(「C++ によるデスクトップ開発」がインストールされていること)
・Python 3(配布用 zip ファイルを作成する場合のみ必要)

手順
① スタートメニューから「x64 Native Tools Command Prompt for VS 2022」を開く
② cd コマンドで、この README.txt があるフォルダへ移動する
③ 以下の2つのコマンドを順に入力する
  cmake -S source -B build/jp-Release -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build/jp-Release
④ 配布用 zip ファイルを作成したい場合は、以下のコマンドを入力する
  py -I -X utf8 tools/pack.py

・最初のコマンドを実行すると、アプリで使用するライブラリ(nlohmann/json と CLI11)が GitHub から自動的にダウンロードされます。
・アプリは「build\jp-Release」フォルダに作成されます。ファイル名は「stuttometer_gui.exe」です。zip ファイルは「dist」フォルダに作成されます。


==================================================
Stuttometer（勝手に！）日本語版
==================================================

This app uses a recording feature built into Windows to save what was happening on your PC when a game stuttered or its sound cut out.
The app outputs this information to files so that an AI such as Claude can analyze why the game stutters.

- To use the app, please download it from the following distribution page.
https://hanzoh-games.itch.io/stuttometer-jp
- How to use the app is explained in "配布する文書\使い方.txt".


Original app

Name: Stuttometer 0.16.2
Author: xdr0p
https://github.com/xdr0p/stuttometer

- The Japanese edition is not published by the original author.
- Please write bug reports and requests about the Japanese edition in the comment section of the distribution page. Please do not contact the original author.


Terms of use

- This app is released under the GNU General Public License Version 3 (GPL-3.0). You may modify and redistribute it under this license. The full text is in "LICENSE".
- The changes made to the original app are listed in "配布する文書\使用条件\元のアプリからの変更点.txt".
- There is no warranty. The author is not responsible for anything that happens as a result of using this app.


Contents of the folders

- "source" folder: Source code of the app.
- "配布する文書" folder: Documents distributed together with the app.
- "tools" folder: Tools for creating and checking the zip file to distribute.

- In the "source" folder, README.md, AGENTS.md, and the .github folder are the files of the original app as they are.


How to create the app from the source code

What you need
- Windows 10 or 11 (64-bit)
- Visual Studio 2022 (with "Desktop development with C++" installed)
- Python 3 (needed only when you create the zip file to distribute)

Steps
1. Open "x64 Native Tools Command Prompt for VS 2022" from the Start menu.
2. Use the cd command to move to the folder that contains this README.txt.
3. Enter the following two commands in order.
  cmake -S source -B build/jp-Release -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build/jp-Release
4. If you want to create the zip file to distribute, enter the following command.
  py -I -X utf8 tools/pack.py

- When you enter the first command, the libraries used by the app (nlohmann/json and CLI11) are downloaded from GitHub automatically.
- The app will be created in the "build\jp-Release" folder. Its file name is "stuttometer_gui.exe". The zip file will be created in the "dist" folder.
