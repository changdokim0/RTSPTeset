#pragma once
#include <optional>

#include "tester/archive_analysis.h"

// Draws an AnalysisReport. Returns the record index of a clicked issue/GOP, if any.
std::optional<size_t> DrawAnalysis(const tester::AnalysisReport& report);
