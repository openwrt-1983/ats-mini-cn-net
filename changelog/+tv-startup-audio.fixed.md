修复换台/起播瞬间的音频破音：mp3 流开头由 ffmpeg 写入的 ID3v2 标签不是音频帧，此前被当作音频块送给解码器，报 `MP3 invalid Huffman code words` / `overran end of bitstream`。现在服务端 avmux v13.5 会跳过该标签，板端也会丢弃误送过来的 ID3 块。
