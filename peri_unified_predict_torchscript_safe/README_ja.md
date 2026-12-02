# peri_unified_predict_torchscript_safe

Point1 CNN_BASE回帰モデルをKR260のPS上でLibTorch CPU推論し、予測したstick3値を現行7-bit AXIのqとして送るアプリです。このZIPにはアプリのC++ソースと、収集用コードから利用するAXI・カメラ・ArUco・エンコーダ・ワイヤ調整・安全ログの共通ソースを同梱しています。別のリポジトリフォルダを参照せずにビルドできます。

## ZIPに含むもの

- 回帰推論アプリ: `main.cpp`、`torchscript_regressor.*`、`prediction_logger.*`
- TorchScript変換: `export_pth_to_torchscript.py`
- AXI/収集共通部: `command.*`、`protocol.hpp`、`camera.*`、`aruco_detector.*`、`encoder.*`、`wire_adjuster.*`、`safety_logger.*`
- 停止キー監視: `emergency_monitor.*`
- 変換済みモデル: `models/` にexpert・algorithm・commandの `.pt` と `.yaml`
- 単独ビルド用Makefile

## ZIP外で必要なもの

変換済みの3方式分の `.pt` と `.yaml` はZIP内の `models/` に含めています。アプリ起動時に、収集アプリと同じ英語表示 `Battery voltage at start [V]:` に従い、実験開始前に測定したバッテリー電圧をV単位で入力してください（`--battery-voltage 12.3` のように指定することもできます）。入力値は `prediction_log.csv` の各行と `emergency_stop.csv` に記録します。電圧はPSから自動計測せず、実測値を記録する方式です。

実機で動かすには、次の環境が別途必要です。

1. KR260用カメラ校正ファイル。既定パスは `/home/ubuntu/yaml/camera_many.yaml`
2. KR260上のOpenCV開発ファイルと、C++ヘッダ/共有ライブラリを含むPyTorch（LibTorch）
3. カメラ、KR260 AXI/PL、実機ハードウェア環境
4. 再変換する場合は元の学習済みcheckpoint `*_best_model.pth`

アプリのソースと変換済みモデルはこのZIPに入っています。カメラ校正データとKR260の実行環境は別途必要です。

## 1. PCでcheckpointをTorchScriptへ変換

学習時と同じPython/PyTorch環境で実行します。VS CodeでF5を押す場合は、スクリプト冒頭の `PTH_PATH` にチェックポイントのパスを設定してください。`PT_PATH` と `YAML_PATH` が `None` なら、入力 `.pth` と同じフォルダへ自動保存します。方式は `METHOD` で指定します。コマンドライン引数を使う場合は、下記のように指定できます。

```bash
python3 export_pth_to_torchscript.py \
  --pth /path/to/C04_CNN_BASE/s1001/best_model.pth \
  --pt /path/to/models/cnn_base_expert.pt \
  --method expert
```

`--method` は `expert`、`algorithm`、`command` のいずれかです。方式ごとにcheckpointを指定して変換してください。出力先に `.pt` と対応する `.yaml` が作られます。

## 2. KR260へ配置してビルド

ZIPをKR260上で展開します。変換済みモデルは `models/` に入っています。

```bash
cd peri_unified_predict_torchscript_safe
make check-env
make -j1
```

`make check-env` でPyTorchのinclude/lib、C++ ABI、OpenCVを確認します。エラーが出る場合は、KR260のPyTorchがC++開発用ヘッダとライブラリを含むか確認してください。

## 3. 先にプレビュー

```bash
./peri_unified_predict_torchscript_safe \
  --preview \
  --model models/P1_expert_model.pt \
  --config models/P1_expert_model.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment P1_expert_preview \
  --max-steps 30
```

expertの代わりにalgorithmを確認する場合は `models/P1_algolithm_model.pt` と `.yaml`、commandの場合は `models/P1_command_model.pt` と `.yaml` を指定します。

プレビューはAXIハードウェア、エンコーダ、ワイヤ設定にアクセスせず、画像取得・ArUco判定・推論・ログ保存を行います。

## 4. 実機推論

```bash
sudo ./peri_unified_predict_torchscript_safe \
  --model models/P1_expert_model.pt \
  --config models/P1_expert_model.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 1_expert_Point1_01 \
  --max-steps 100

sudo ./peri_unified_predict_torchscript_safe \
  --model models/P1_algorithm_model.pt \
  --config models/P1_algorithm_model.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 2_algorithm_Point1_01 \
  --max-steps 100

sudo ./peri_unified_predict_torchscript_safe \
  --model models/P1_command_model.pt \
  --config models/P1_command_model.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 3_command_Point1_01 \
  --max-steps 100
```

起動時に配線姿勢・安全状態の確認を求めます。実機では非常時に使える物理モータ電源遮断手段を用意してください。

接触を自動検知するセンサ機能はありません。接触時は `e` キー（Enter不要）またはCtrl+Cで停止要求を出してください。PSは次の指令を止めますが、すでにPLが実行中のストロークは瞬時に中断できません。停止後、ゴール未検出でPL動作が完了している場合は、接触が解消されロボットが停止したことを確認してから姿勢をq=50に戻すか尋ねます。動作完了を確認できない場合は、姿勢復帰を送らず物理電源遮断を促します。

`prediction_log.csv` は、データ収集側の `legacy_log.csv` と同じ列名・並び順の36列を先頭に持ち、推論値と処理時間、実行状態を後ろに追加した形式です。`index` は1始まり、`timestamp` はミリ秒まで、`image_path` は実験フォルダからの相対パスです。推論アプリで取得できないコマンドIDは空欄にします。入力した電圧は `start_battery_voltage_v` に記録されます。非常停止情報は引き続き `emergency_stop.csv` に保存します。

ログは `data/<YYYYMMDD_HHMMSS>_<experiment>/` に保存されます。たとえば `--experiment 3_command_Point1_01` を指定すると、`data/20261116_103558_3_command_Point1_01/` のようなフォルダが作られます。

## 入出力仕様

- 学習入力: グレースケール画像を高さ160×幅90へリサイズ後、3チャンネルへ複製しImageNet mean/stdで正規化
- TorchScript入力: `float32 [1,3,160,90]`
- TorchScript出力: `float32 [1,1]`。学習目標は `stick3/100`
- アプリ内で100倍し、0〜100へクリップ、四捨五入してqとしてAXIへ送信
- 既定stroke: 2000
- ゴール判定: ArUco ID 0、Z<=300 mm、|angle|<=15°

## 収録元

AXI・カメラ・ArUco・エンコーダ等の共通コードは、`peri_unified_aruco_collect_stage12_feedback_preview` を基に同梱しています。停止キー監視は `peri_AXI_predict_torchscript_safe` から同梱しています。収集アプリ本体や、そのアプリ専用のTCP/非同期JPEGサーバ機能は推論側では使用しないため含めていません。
