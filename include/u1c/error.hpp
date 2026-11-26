// Typed kernel failures returned through Result; hosts localize codes independently.
#pragma once

#include <string>
#include <utility>

namespace u1c {

enum class ErrKind { InvalidArgument, Session, Threemf, Parse, NotFound, Init, Io, Internal };

// Numeric values are not a serialized protocol.
enum class ErrorCode {
  InvalidOptionType,
  InvalidOptionValue,
  UnknownOption,
  ConflictingOptions,
  RequiredArgumentMissing,
  InvalidInputPath,
  InvalidOutputPath,
  UnknownMachine,
  UnknownProcessPreset,
  IncompatibleProcessPreset,
  UnknownFilamentPreset,
  IncompatibleFilamentPreset,
  NoCompatibleFilamentPreset,
  InvalidFilamentAssignment,
  InvalidSession,
  InputFileNotFound,
  InputReadFailed,
  OutputWriteFailed,
  ArchiveCreationFailed,
  NotInitialized,
  InvalidAssetConfiguration,
  RequiredAssetMissing,
  RequiredAssetReadFailed,
  RequiredAssetInvalid,
  RequiredMachinePresetMissing,
  RequiredProcessPresetMissing,
  Invalid3mfArchive,
  Duplicate3mfEntry,
  Required3mfEntryMissing,
  Invalid3mfReference,
  Cyclic3mfReference,
  MalformedInput,
  UnsupportedInputVersion,
  UnsupportedInputFeature,
  InvalidGeometry,
  InvalidTransform,
  EmptyModel,
  InvalidSceneStructure,
  SceneLimitExceeded,
  GlbColorLimitExceeded,
  UnrecognizedFilamentConfiguration,
  InvariantViolation,
  UnexpectedException,
  UnknownException,
};

/** @return The broad category assigned to a specific error code. */
constexpr ErrKind error_kind(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::InvalidOptionType:
    case ErrorCode::InvalidOptionValue:
    case ErrorCode::UnknownOption:
    case ErrorCode::ConflictingOptions:
    case ErrorCode::RequiredArgumentMissing:
    case ErrorCode::InvalidInputPath:
    case ErrorCode::InvalidOutputPath:
    case ErrorCode::UnknownMachine:
    case ErrorCode::UnknownProcessPreset:
    case ErrorCode::IncompatibleProcessPreset:
    case ErrorCode::UnknownFilamentPreset:
    case ErrorCode::IncompatibleFilamentPreset:
    case ErrorCode::NoCompatibleFilamentPreset:
    case ErrorCode::InvalidFilamentAssignment:
      return ErrKind::InvalidArgument;
    case ErrorCode::InvalidSession:
      return ErrKind::Session;
    case ErrorCode::InputFileNotFound:
      return ErrKind::NotFound;
    case ErrorCode::InputReadFailed:
    case ErrorCode::OutputWriteFailed:
    case ErrorCode::ArchiveCreationFailed:
      return ErrKind::Io;
    case ErrorCode::NotInitialized:
    case ErrorCode::InvalidAssetConfiguration:
    case ErrorCode::RequiredAssetMissing:
    case ErrorCode::RequiredAssetReadFailed:
    case ErrorCode::RequiredAssetInvalid:
    case ErrorCode::RequiredMachinePresetMissing:
    case ErrorCode::RequiredProcessPresetMissing:
      return ErrKind::Init;
    case ErrorCode::Invalid3mfArchive:
    case ErrorCode::Duplicate3mfEntry:
    case ErrorCode::Required3mfEntryMissing:
    case ErrorCode::Invalid3mfReference:
    case ErrorCode::Cyclic3mfReference:
      return ErrKind::Threemf;
    case ErrorCode::MalformedInput:
    case ErrorCode::UnsupportedInputVersion:
    case ErrorCode::UnsupportedInputFeature:
    case ErrorCode::InvalidGeometry:
    case ErrorCode::InvalidTransform:
    case ErrorCode::EmptyModel:
    case ErrorCode::InvalidSceneStructure:
    case ErrorCode::SceneLimitExceeded:
    case ErrorCode::GlbColorLimitExceeded:
    case ErrorCode::UnrecognizedFilamentConfiguration:
      return ErrKind::Parse;
    case ErrorCode::InvariantViolation:
    case ErrorCode::UnexpectedException:
    case ErrorCode::UnknownException:
      return ErrKind::Internal;
  }
  return ErrKind::Internal;
}

class Error {
 public:
  ErrorCode code() const noexcept { return code_; }
  ErrKind kind() const noexcept { return error_kind(code_); }
  const std::string& message() const noexcept { return message_; }

 private:
  Error(ErrorCode code, std::string message) : code_(code), message_(std::move(message)) {}

  ErrorCode code_;
  std::string message_;
  friend Error make_error(ErrorCode, std::string);
};

/** @return A typed failure with diagnostic text, independent of host presentation. */
[[nodiscard]] inline Error make_error(ErrorCode code, std::string message) { return Error(code, std::move(message)); }

}  // namespace u1c
