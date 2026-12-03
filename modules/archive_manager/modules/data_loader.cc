/***********************************************************************************
 * Copyright(c) 2024 by Hanwha Vision, Inc.
 *
 * This software is copyrighted by, and is the sole property of Hanwha Vision.
 * All rights, title, ownership, or other interests in the software remain the
 * property of Hanwha Vision. This software may only be used in accordance with
 * the corresponding license agreement. Any unauthorized use, duplication,
 * transmission, distribution, or disclosure of this software is expressly
 * forbidden.
 *
 * This Copyright notice may not be removed or modified without prior written
 * consent of Hanwha Vision.
 *
 * Hanwha Vision reserves the right to modify this software without notice.
 *
 * Hanwha Vision, Inc.
 * KOREA
 * http://www.hanwhavision.co.kr
 *********************************************************************************/

/**
 * @file    data_loader.cc
 * @brief
 * @author    cd.kim@hanwha.com
 *
 * @date    2024.06.19
 * @version    1.0
 */

#include "data_loader.h"
#include "archive_define.h"
#include "blaze_logger.h"

DataLoader::DataLoader() {}

DataLoader::~DataLoader() {}

std::optional<std::pair<ArchiveIndexHeader, ArchiveObject>> DataLoader::LoadData(ArchiveChunkReadType achive_gov_read_type) {
  std::optional<std::pair<ArchiveIndexHeader, ArchiveObject>> arhive_data = std::nullopt;
  return arhive_data;
}

bool DataLoader::LoadData(std::ifstream& file_handle_, ArchiveIndexHeader& index_header) {
  if (index_header.packet_size < 0 || index_header.packet_size > 100000000)
    return false;

  if (data_buffer_size_ < index_header.packet_size) {
    data_buffer_ = std::shared_ptr<char>(new char[index_header.packet_size], [](char* ptr) { delete[] ptr; });
    data_buffer_size_ = index_header.packet_size;
  }

  // A failed or short read leaves failbit set, and every later tellg/seekg/read on the stream fails
  // until it is cleared: one bad chunk made the rest of the file unreadable.
  file_handle_.clear();
  std::streampos currentPos = file_handle_.tellg();
  file_handle_.seekg(0, std::ios::end);
  long long fileSize = file_handle_.tellg();
  file_handle_.seekg(currentPos);

  // A chunk may end exactly at the end of the file (">=" rejected the last chunk of such a file).
  if (static_cast<long long>(index_header.file_offset) + index_header.packet_size > fileSize)
    return false;

  data_size_ = index_header.packet_size;
  file_handle_.seekg(index_header.file_offset, std::ios::beg);
  if (file_handle_.fail()) {
    file_handle_.seekg(0, std::ios::beg);
    return false;
  }
  file_handle_.read(data_buffer_.get(), index_header.packet_size);
  std::streamsize bytesRead = file_handle_.gcount();
  if (bytesRead != index_header.packet_size)
    return false;

  return true;
}

bool DataLoader::LoadPeekData(std::ifstream& file_handle_, ArchiveIndexHeader& index_header) {
  if (index_header.packet_size < 0 || index_header.packet_size > 100000000)
    return false;

  if (data_buffer_size_ < index_header.packet_size) {
    data_buffer_ = std::shared_ptr<char>(new char[index_header.packet_size], [](char* ptr) { delete[] ptr; });
    data_buffer_size_ = index_header.packet_size;
  }

  file_handle_.clear();  // see LoadData
  std::streampos currentPos = file_handle_.tellg();
  file_handle_.seekg(0, std::ios::end);
  long long fileSize = file_handle_.tellg();
  file_handle_.seekg(currentPos);

  if (static_cast<long long>(index_header.file_offset) + index_header.packet_size > fileSize)
    return false;

  data_size_ = index_header.packet_size;
  file_handle_.seekg(index_header.file_offset, std::ios::beg);
  if (file_handle_.fail()) {
    file_handle_.seekg(0, std::ios::beg);
    return false;
  }

  int mempos = 0;
  int header_size = 0;
  int header_count = 0;
  file_handle_.read(data_buffer_.get(), sizeof(int) * 2);
  memcpy(&header_size, data_buffer_.get(), sizeof(int));
  mempos += sizeof(int);
  memcpy(&header_count, data_buffer_.get() + mempos, sizeof(int));
  mempos += sizeof(int);

    // header_size is read from the file: it must stay within this chunk (= the allocated buffer)
  if (header_size < static_cast<int>(sizeof(int) * 2) || header_size > index_header.packet_size 
    || header_count < 0 || header_count > ARCHIVER_CHUNK_MAX_SIZE) {
    BLAZE_LOG_ERROR("FAIL LoadFrames Header header_size[{}],header_count[{}]", header_size, header_count);
    return false;
  }

  file_handle_.read(data_buffer_.get() + mempos, header_size - mempos);

  for (int i = 0; i < header_count; i++) {
    ArchiveType archive_type = kArchiveTypeNone;
    memcpy(&archive_type, data_buffer_.get() + mempos, sizeof(ArchiveType));
    mempos += sizeof(ArchiveType);
    if (archive_type == kArchiveTypeFrameVideo) {
      std::shared_ptr<VideoData> video = std::make_shared<VideoData>();
      memcpy(&video->archive_header, data_buffer_.get() + mempos, sizeof(VideoHeader));
      video->packet_size = video->archive_header.packet_size;
      if (video->packet_size > static_cast<unsigned int>(index_header.packet_size - header_size))
        return false;

      file_handle_.read(data_buffer_.get() + header_size, video->packet_size);
      // `index_header` is the reader's cached index entry: changing its packet_size (as this did)
      // made later full reads of the same chunk read a truncated chunk. Only the loaded size changes.
      data_size_ = static_cast<unsigned int>(header_size) + video->packet_size;
      break;
    }
    else if (archive_type == kArchiveTypeAudio) {
      continue;
    }
    else if (archive_type == kArchiveTypeMeta) {
      continue;
    }
  }

  return true;
}

const std::shared_ptr<char> DataLoader::GetData() {
  return data_buffer_;
}