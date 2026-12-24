SimpleGrain ビルド手順
必要: CMake、Git、C++コンパイラ (Windows: Visual Studio の「C++によるデスクトップ開発」 / Mac: Xcode)

このフォルダで:
  cmake -B build -DCMAKE_BUILD_TYPE=Release
  cmake --build build --config Release

出力: build/SimpleGrain_artefacts/Release/ の VST3 / AU / Standalone
VST3の置き場所:
  Windows: C:\Program Files\Common Files\VST3
  Mac: ~/Library/Audio/Plug-Ins/VST3   (AUは ~/Library/Audio/Plug-Ins/Components)

使い方: MIDIトラックに挿し、音声ファイルを読み込んで鍵盤を押す (C3/中央のドで原音の高さ)
