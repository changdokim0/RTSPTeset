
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
 * @file    reader_object.cc
 * @brief
 * @author    cd.kim@hanwha.com
 *
 * @date    2024.06.19
 * @version    1.0
 */

#include "reader_object.h"
#include "blaze_logger.h"

ReaderObject::ReaderObject(MediaProfile pfofile_type) : profile_type_(pfofile_type) {
  file_indexer_ = std::make_shared<FileIndexer>();
  data_loader_ = std::make_shared<DataLoader>();
}

ReaderObject::~ReaderObject() {
  try {
    if (file_handle_.is_open())
      file_handle_.close();
  } catch (const std::ios_base::failure& e) {
    BLAZE_LOG_ERROR("IOStreams Exception caught in ReaderObject destructor: {}", e.what());
  } catch (const std::exception& e) {
    BLAZE_LOG_ERROR("Exception caught in ReaderObject destructor: {}", e.what());
  } catch (...) {
    BLAZE_LOG_ERROR("Unknown exception caught in ReaderObject destructor");
  }
}

bool ReaderObject::isOpen() const {
  return file_handle_.is_open();
}

bool ReaderObject::FileOpen(std::string file_name) {
  if (file_handle_.is_open())
    file_handle_.close();

  file_handle_.clear();  // a failed read on the previous file must not leave the stream in a fail state
  file_handle_.open(file_name, std::ios::binary);
  if (file_handle_.is_open()) {
    cur_file_name_ = file_name;
    std::error_code ec;  // the file can disappear in between (deleted for space): no exception
    const auto size = std::filesystem::file_size(file_name, ec);
    cur_file_size_ = ec ? 0 : size;
    BLAZE_LOG_INFO("[ArchiveL]########### Read File Open [{}]", file_name.c_str());
    return true;
  } else {
    cur_file_name_ = "";
    cur_file_size_ = 0;
    BLAZE_LOG_ERROR("[ArchiveL]########### Read File Open Fail [{}]", file_name.c_str());
    return false;
  }
}

void ReaderObject::SetInfo( std::string session_id) {
  session_id_ = session_id;
}

void ReaderObject::SetFiles(std::shared_ptr<std::deque<Archive_FileInfo>> file_list, ArchiveReadType direction) {
  if (file_list_)
    file_list_->clear();
  file_list_ = file_list;
  file_list_direction_ = direction;
}

bool ReaderObject::ParseMainHeader() {
  if (!isOpen())
    return false;

  return file_indexer_->ParseMainHeader(file_handle_);
}

std::shared_ptr<FileIndexer> ReaderObject::GetIndexer() {
  return file_indexer_;
}

std::shared_ptr<DataLoader> ReaderObject::GetDataLoader(){
  return data_loader_;
}

bool ReaderObject::LoadMedia(ArchiveIndexHeader& index_header) {
  return data_loader_->LoadData(file_handle_, index_header);
}

bool ReaderObject::LoadDataByIndex(unsigned long long time_stamp_msec, ArchiveReadType archive_read_type) {
  
  file_indexer_->SetIndexPosition(time_stamp_msec, archive_read_type);
  read_request_time_ = time_stamp_msec;

  std::shared_ptr<ArchiveIndexHeader> index = file_indexer_->GetIndexHeader();
  if (index == nullptr) {
    BLAZE_LOG_ERROR("[ArchiveL]GetIndexHeader timestamp error");
    return false;
  }
  bool ret = false;
  while (index != nullptr) {
    if (data_loader_->LoadData(file_handle_, *index)) {
      if (index->type == kArchiveTypeGopVideo) {
        ret = reader_stream_chunk.LoadFrames(data_loader_->GetData(), data_loader_->GetDataSize(), index->encryption_type);
        if (ret)
          ret = ResetToCurrentTime(archive_read_type);

        if (ret)
          break;
      }
    }

    if (archive_read_type == kArchiveReadNext)
      index = file_indexer_->GetNextIndex();
    else
      index = file_indexer_->GetPrevIndex();
  }

  if (!ret) {
    BLAZE_LOG_ERROR("[ArchiveL] LoadData error");
    return false;
  }

  return true;
}

std::shared_ptr<ArchiveChunkBuffer> ReaderObject::GetStreamChunk(ArchiveChunkReadType GovReadType) {
  std::shared_ptr<ArchiveChunkBuffer> chunk_buffer = reader_stream_chunk.GetStreamChunk(read_frame_position_msec_, GovReadType);
  return chunk_buffer;
}

std::shared_ptr<ArchiveChunkBuffer> ReaderObject::GetStreamGop(ArchiveChunkReadType GovReadType) {
  std::shared_ptr<ArchiveChunkBuffer> chunk_buffer = reader_stream_chunk.GetStreamGop(read_frame_position_msec_, GovReadType);
  return chunk_buffer;
}

std::shared_ptr<BaseBuffer> ReaderObject::GetPrevData(ArchiveType get_video_type) {
  std::shared_ptr<BaseBuffer> buffer = nullptr;
  std::shared_ptr<ArchiveIndexHeader> header = file_indexer_->GetPrevIndex();
  if (header != nullptr) {
    if (read_frame_type == kReadTypeIFrameOnly) {
      if (!data_loader_->LoadPeekData(file_handle_, *header)) {
        return nullptr;
      }
    } else {
      if (!data_loader_->LoadData(file_handle_, *header))
        return nullptr;
    }

    if (header->type == kArchiveTypeGopVideo || header->type == kArchiveTypeNone) {
      reader_stream_chunk.LoadFrames(data_loader_->GetData(), data_loader_->GetDataSize(), header->encryption_type);
      std::shared_ptr<ArchiveChunkBuffer> chunk_buffer = reader_stream_chunk.GetStreamChunk(read_frame_position_msec_, kArchiveChunkReadFull);
      //read_frame_position_msec_ = read_request_time_;
      return chunk_buffer;
    }
  }

  return nullptr;
}

bool ReaderObject::ResetToCurrentTime(ArchiveReadType archive_read_type) {
  unsigned long long read_request_time = read_request_time_;
  bool ret = reader_stream_chunk.SeekToTime(read_request_time, archive_read_type);
  if (ret)
    read_frame_position_msec_ = read_request_time;
  return ret;
}

std::optional<std::vector<std::shared_ptr<StreamBuffer>>> ReaderObject::GetNextData(ArchiveType get_video_type) {
  std::vector<std::shared_ptr<StreamBuffer>> buffers;

  std::shared_ptr<StreamBuffer> buffer = nullptr;
  if (get_video_type == kArchiveTypeFrameVideo || get_video_type == kArchiveTypeNone) {
    while (true) {
      buffer = reader_stream_chunk.GetForwardData();
      if (buffer != nullptr) {
        if (buffer->archive_type == kArchiveTypeFrameVideo)
          read_frame_position_msec_ = buffer->timestamp_msec;
        buffers.push_back(buffer);
      }

      auto current_data = reader_stream_chunk.GetCurrentData();
      if (current_data == nullptr || current_data->archive_type == kArchiveTypeFrameVideo)
        break;
    }
  }
  if(read_frame_type == kReadTypeIFrameOnly && reader_stream_chunk.GetDataIndex() >= 1 && buffers.size() > 0) {
    std::shared_ptr<StreamBuffer> buffer = buffers.front();
    buffers.clear();
    if (true) {
      if (auto v_buffer = std::dynamic_pointer_cast<VideoData>(buffer)) {
        if (v_buffer->archive_header.frameType == Pnx::Media::VideoFrameType::I_FRAME) {
          buffers.push_back(buffer);
        }
      }
    }
	}
  if (buffers.size() > 0)
    return buffers;

  std::shared_ptr<ArchiveIndexHeader> header = file_indexer_->GetNextIndex();
  if (header != nullptr) {
    if (read_frame_type == kReadTypeIFrameOnly) {
      if (!data_loader_->LoadPeekData(file_handle_, *header)) {
        return std::nullopt;
      }
    }
    else
    {
      if (!data_loader_->LoadData(file_handle_, *header))
        return std::nullopt;
    }

    if (header->type == kArchiveTypeGopVideo) {
      reader_stream_chunk.LoadFrames(data_loader_->GetData(), data_loader_->GetDataSize(), header->encryption_type, read_frame_type);
      while (true) {
        buffer = reader_stream_chunk.GetForwardData();
        if (buffer != nullptr) {
          if (buffer->archive_type == kArchiveTypeFrameVideo)
            read_frame_position_msec_ = buffer->timestamp_msec;
          buffers.push_back(buffer);
        }
        auto current_data = reader_stream_chunk.GetCurrentData();
        if (current_data == nullptr || current_data->archive_type == kArchiveTypeFrameVideo)
          break;
      }
    } 
  }

  if (buffers.size() > 0)
    return buffers;
  else
    return std::nullopt;
}



std::optional<Archive_FileInfo> ReaderObject::GetPrevFile() {
  if (file_list_ == nullptr || file_list_->size() <= 0)
    return std::nullopt;
  if (file_list_direction_ != kArchiveReadPrev) {
    // Searched for reading forward (its files are after the current one): search again.
    file_list_->clear();
    return std::nullopt;
  }

  Archive_FileInfo file_info = file_list_->back();
  file_list_->pop_back();
  opened_file_timestamp_ = file_info.time_stamp_;
  return file_info;
}

std::optional<Archive_FileInfo> ReaderObject::GetNextFile() {
  if (file_list_ == nullptr || file_list_->size() <= 0)
    return std::nullopt;
  if (file_list_direction_ != kArchiveReadNext) {
    // Searched for reading backward (e.g. by Seek(Prev): its files are before the current one).
    // Taking its front would jump back to the oldest file found: search again instead.
    file_list_->clear();
    return std::nullopt;
  }

  Archive_FileInfo file_info = file_list_->front();
  file_list_->pop_front();
  opened_file_timestamp_ = file_info.time_stamp_;
  return file_info;
}

unsigned long long ReaderObject::GetChunkEndTime() {
  return read_frame_position_msec_ + (int)reader_stream_chunk.GetFrameDuration();
}

bool ReaderObject::IsInGOP(const PnxMediaTime& time) {
  return reader_stream_chunk.IsInGOP(time);
}

void ReaderObject::ClearFileList() {
  if (file_list_)
    file_list_->clear();
}
