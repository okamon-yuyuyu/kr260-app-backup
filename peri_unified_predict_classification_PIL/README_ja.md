
# peri_unified_predict_classification_torchscript

Point1 の画像専用 stick3 分類モデルを KR260 PS 上で推論し、予測した stick3 値を AXI に送る C++ アプリケーションです。既存の `peri_unified_predict_regression_torchscript` と同じカメラ、ArUco ゴール判定、AXI 制御、緊急停止、ログの流れを使います。

## 推論の流れ

1. カメラ画像をグレースケール化し、幅90・高さ160へ bilinear resize
2. 3チャンネルへ複製し、ImageNet mean/std で正規化
3. TorchScript が返す logits `[1,K]` の argmax を class_id とする
4. 設定ファイルの `class_values[class_id]` から stick3 指令値を得る
5. stick3 値を q として AXI へ送信

クラス数 K は手法によって異なります（expert 30、algorithm 38、command 8）。クラスIDは各モデルの class map と同じ並びである必要があります。コードは TorchScript 出力形状と class_values の長さを照合し、不一致や非有限 logits を検出すると送信を停止します。expert の学習例がないラベルも class map から削除せず、学習成果物に記録された全クラスをそのまま設定してください。

## モデルファイル

モデル重みはこのプロジェクトに含めません。選択した学習runの TorchScript `.pt` を `models/` に置き、対応する YAML を作成してください。YAML の `class_values` はその run のクラス対応表と完全に同じ順番にします。
## ビルド

Ubuntu 22.04 / KR260 で OpenCV 開発パッケージ、C++17 対応コンパイラ、Python PyTorch が利用できる環境で:

```bash
make check-env
make -j2
```

`TORCH_ROOT` と ABI は Makefile が Python の PyTorch から取得します。LibTorch が Python パッケージに含まれない場合は、既存PSプロジェクトと同じ環境設定を使ってください。

## 実行

まず、モータへ送信しないプレビューでカメラ・モデル・ログを確認します:

```bash
./peri_unified_predict_classification_torchscript \
  --preview \
  --model models/P1_expert_classification.pt \
  --config models/P1_expert_classification.yaml \
  --experiment preview_expert \
  --max-steps 30
```

AXI 実行は既存回帰PSと同じハードウェア確認・電圧入力・姿勢準備を行ってから実行します:

```bash
# 熟練操縦者
sudo ./peri_unified_predict_classification_torchscript \
  --model models/P1_expert_image_classification.pt \
  --config models/P1_expert_image_classification.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 1_expert_image_class_Point1_01 \
  --max-steps 100

sudo ./peri_unified_predict_classification_torchscript \
  --model models/P2_expert_image_classification.pt \
  --config models/P2_expert_image_classification.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 1_expert_image_class_Point2_01 \
  --max-steps 100

```

```bash
# アルゴリズム
sudo ./peri_unified_predict_classification_torchscript \
  --model models/P1_algorithm_image_classification.pt \
  --config models/P1_algorithm_image_classification.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 2_algorithm_image_class_Point1_01 \
  --max-steps 100

sudo ./peri_unified_predict_classification_torchscript \
  --model models/P2_algorithm_image_classification.pt \
  --config models/P2_algorithm_image_classification.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 2_algorithm_image_class_Point2_01 \
  --max-steps 100  
```

```bash
# コマンド固定
sudo ./peri_unified_predict_classification_torchscript \
  --model models/P1_command_image_classification.pt \
  --config models/P1_command_image_classification.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 3_command_image_class_Point1_01 \
  --max-steps 100

sudo ./peri_unified_predict_classification_torchscript \
  --model models/P2_command_image_classification.pt \
  --config models/P2_command_image_classification.yaml \
  --camera-yaml /home/ubuntu/yaml/camera_many.yaml \
  --experiment 3_command_image_class_Point2_01 \
  --max-steps 100
```


起動前に機械側の非常停止手段を使用可能にしてください。実行中は `e` または Ctrl+C で停止要求を出せます。ゴール ArUco ID 0 の検出後は新しい移動指令を送りません。姿勢 q=50 への復帰は既存PS同様、停止を確認した後に対話で選択します。

## 出力

各実行を `data/<timestamp>_<experiment>/` に保存します。

- `prediction_log.csv`: class_id、softmax confidence、対応する stick3、送信 q、推論時間、エンコーダ値、ArUco情報
- `images/`: 推論画像とゴール検出画像
- `emergency_stop.csv`: 中断時の停止情報

`--preview` では画像推論とログだけを行い、`/dev/mem` や AXI にはアクセスしません。エンコーダ値はログ記録用であり、分類モデルの入力には使用しません。

