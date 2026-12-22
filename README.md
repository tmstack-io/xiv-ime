# xivime

LinuxのFFXIV（XIVLauncher.Core + Wine）で、fcitx5 + Mozcの日本語入力をWindowsと同じ挙動で使うためのブリッジ。

- 変換中の文字と候補一覧は、ゲーム自身がWindows版と同じ見た目で描く。
- チャット欄の外では、日本語入力がオンのままでもキーは操作として働く。
- オン・オフはfcitx5の設定どおり（半角/全角、変換・無変換など）。
- Dalamudには依存しない。ゲームのメモリも読まない。

仕組みは[DESIGN.md](DESIGN.md)を参照。

## 必要なもの

- Arch系のLinux（Omarchyで確認）
- XIVLauncher.Coreと、その管理下のWine（`~/.xlcore`）
- fcitx5とfcitx5-mozc
- ビルド用: `base-devel`と`zig`（zigはWindows向けのCコンパイラとして使う）

## 導入

```sh
git clone https://github.com/tmstack-io/xiv-ime.git
cd xiv-ime
makepkg -si        # ビルドしてpacmanで入れる
xivime install     # ゲームとランチャーを閉じてから、自分のユーザーで実行する
```

パッケージが置くもの:

| 場所 | 内容 |
|---|---|
| `/usr/bin/xivimed` | 常駐プロセス。fcitx5と話す |
| `/usr/lib/systemd/user/xivimed.service` | 常駐プロセスのユーザーサービス |
| `/usr/lib/xivime/xivime.ime` | Wineに読み込ませるIME（Windows形式のDLL） |
| `/usr/bin/xivime` | 下の設定を行うコマンド |

`xivime install`が行うこと:

| 場所 | 内容 |
|---|---|
| `~/.xlcore/wineprefix`の`system32` | `xivime.ime`をコピーする |
| 同プレフィックスのレジストリ | キーボードレイアウト`04110411`と`04090409`の`Ime File`を`xivime.ime`にする |
| 同上 | `ffxiv_dx11.exe`に対してだけ`msctf.dll`を無効にする（候補一覧を出すため） |
| systemd（ユーザー） | `xivimed.service`を有効にして起動する。以後はログイン時に起動する |

ランチャー側の設定:

- 「FixIM」（`XMODIFIERS=@im=null`）はオンのままにする。オフだとX11側の入力メソッドとキーを取り合う。
- DalamudのFFXIV IME Bridgeプラグインは無効にする。

## 更新

```sh
git pull
makepkg -si
xivime install     # ゲームを閉じてから
```

プレフィックスの中のIMEはコピーなので、パッケージを更新しただけでは古いままになる。
`xivime install`がコピーし直し、常駐プロセスも起動し直す。
両者の版が食い違っている間はIMEが開かないだけで、キーはそのままゲームに届く。

## ほかのものが更新されたとき

`xivime install`のやり直しが要るのは、xivime自体を更新したときと、プレフィックスを作り直したときだけ。

| 更新されたもの | やり直し | 理由 |
|---|---|---|
| Dalamud | 不要 | xivimeはDalamudを使わない。パッチ直後にDalamudが止まっている間も動く |
| XIVLauncher本体 | 不要 | 設定の書き込み先（`~/.xlcore/wineprefix`）は残る |
| ゲームのパッチ | 不要 | 設定は実行ファイル名（`ffxiv_dx11.exe`）に結び付いている。名前が変わらない限り効く |
| ランチャー管理下のWine | 不要のはず | 下の注を参照 |
| xivime自体 | 要る | プレフィックスの中のIMEはコピーなので、古いまま残る |
| プレフィックスの削除・作り直し | 要る | IMEのファイルもレジストリの設定も消える |

Wineが新しい版に入れ替わると、Wineはプレフィックスを自動で更新する。
Wine 10.8の更新内容（`wine.inf`）には、xivimeが書いた設定（`04110411`・`04090409`の`Ime File`、`ffxiv_dx11.exe`の`msctf`無効化）を書き換えるものがなく、
`system32`の`xivime.ime`を消すものもない。
ただし、実際の入れ替えはまだ経験していない。新しいWineでIMEの扱い自体が変わる可能性もあるので、入れ替わったら一度変換を試す。

ランチャーの「FixIM」がオフに戻った場合は、やり直しではなく、オンに戻す。

更新のあとは`xivime status`で登録が残っているかを確かめられる。
外れていれば、ゲームを閉じて`xivime install`を実行する。

## 削除

ゲームを閉じてから実行する。

```sh
xivime uninstall   # プレフィックスから外し、サービスを止める。Wine内蔵のIMEに戻る
sudo pacman -R xivime
```

## 状態の確認

```sh
xivime status
```

| 症状 | 見るところ |
|---|---|
| 日本語入力がオンにならない | `xivime status`と`systemctl --user status xivimed`。常駐プロセスが止まっていればIMEは開かず、キーはそのままゲームに届く |
| 〃 | `~/.xlcore/wineprefix/drive_c/xivime.log`。接続の成否だけが書かれる |
| 候補一覧が出ない | `xivime status`で`msctf.dll`が無効になっているか |
| ゲームが起動しない | `xivime uninstall`で元に戻る |

## 設定

`xivime`コマンドは環境変数で動作を変えられる。

| 変数 | 既定値 | 内容 |
|---|---|---|
| `XIVIME_PREFIX` | `~/.xlcore/wineprefix` | 対象のWineプレフィックス |
| `XIVIME_WINE` | XIVLauncher管理下の最新のWine | 使うwine |
| `XIVIME_MSCTF` | `disable` | `keep`で`msctf.dll`に触れない |
| `XIVIME_DAEMON` | `manage` | `skip`でサービスに触れない |
| `XIVIME_IME` | `/usr/lib/xivime/xivime.ime` | 入れるIMEのファイル |

候補にMozcの説明（`[カタカナ]`など）を残したい場合は、`systemctl --user edit xivimed`で
`ExecStart`に`--annotations`を付ける。

## 開発

```sh
make               # build/にIMEと常駐プロセスを作る
make check XIVIME_PREFIX=/path/to/scratch-prefix
```

`make check`は、専用のfcitx5と見えない画面の中で全体を動かして確かめる。
デスクトップにもMozcの学習にも影響しない。sway、Xwayland、pythonが要る。
`XIVIME_PREFIX`には、ゲームのものではない空のプレフィックスを指定する（`WINEPREFIX=... wineboot -i`で作る）。

作業上の決まりは[AGENTS.md](AGENTS.md)にある。

## ライセンス

MIT。[LICENSE](LICENSE)を参照。
