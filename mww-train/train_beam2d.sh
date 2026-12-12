#!/bin/bash
cd ~/workspace/xiaoya-kernel/mww-train
export LD_LIBRARY_PATH=$(echo $PWD/.venv/lib/python*/site-packages/nvidia/*/lib | tr " " ":")
export CUDA_CACHE_PATH=$PWD/.cuda-cache
export TF_CPP_MIN_LOG_LEVEL=1
export CUDA_VISIBLE_DEVICES=0
exec .venv/bin/python -m microwakeword.model_train_eval \
  --training_config=training_parameters_beam2d.yaml \
  --train 1 --restore_checkpoint 0 \
  --test_tf_nonstreaming 0 --test_tflite_nonstreaming 0 \
  --test_tflite_nonstreaming_quantized 0 --test_tflite_streaming 0 \
  --test_tflite_streaming_quantized 1 \
  --use_weights best_weights \
  mixednet \
  --pointwise_filters "64,64,64,64" \
  --repeat_in_block "1,1,1,1" \
  --mixconv_kernel_sizes "[5],[7,11],[9,15],[23]" \
  --residual_connection "0,0,0,0" \
  --first_conv_filters 32 --first_conv_kernel_size 5 --stride 3
