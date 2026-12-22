# xivimeで作業するときの決まり

FFXIV（XIVLauncher.Core + Wine）にfcitx5の日本語入力を渡すブリッジ。
全体像は[README.md](README.md)、設計と判断の理由は[DESIGN.md](DESIGN.md)にある。

## 守ること

- **利用者のfcitx5でテストしない。** 打った文字がMozcの学習に残る。
  `scripts/fcitx-sandbox.sh`か`make check`を使う（専用のD-Busセッションとホームディレクトリで動く）。
- **ゲームのプレフィックス（`~/.xlcore/wineprefix`）をテストに使わない。**
  `make check`には別の空のプレフィックスを渡す（`WINEPREFIX=<場所> wineboot -i`で作る）。
- **ゲームのプレフィックスを変えるのは、ゲームが閉じているときだけ。**
  `xivime install` / `xivime uninstall`は起動中なら止まる。ゲームの起動と終了は利用者にしかできない。
- **文字を記録しない。** IMEのログにも常駐プロセスの出力にも、キー・変換中の文字・確定した文字を書かない。
- **壊れたときは、キーがそのままゲームに届く側に倒す。** ゲームのスレッドで期限のない待ちをしない。

## 変更したら

- `make check XIVIME_PREFIX=<空のプレフィックス>`を通す。
- 通信の形（`common/proto.h`のフレーム）を変えたら`XIVIME_PROTO_VERSION`を上げる。
  IMEはプレフィックスにコピーされ、常駐プロセスはパッケージから入るので、片方だけ古い状態が起きる。
- 実ゲームでの確認が要る変更は、確認を1項目ずつ利用者に頼む。
  ゲームからの呼ばれ方を調べるには検証用IME（`probe/`、`make tools`）を使う。

## ビルド

zigが入っていない環境では、`.toolchain/zig.sh`があればMakefileがそれを使う（gitの管理外）。
パッケージは`makepkg -si`。zigを入れずに試すなら`ZIG=$PWD/.toolchain/zig.sh makepkg -d`。
