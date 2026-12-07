#pragma once

/// @file sonare_cli_args.h
/// @brief The parsed native CLI invocation and the parser that produces it.

#include <sonare/sonare_c.h>

#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "util/constants.h"
#include "util/types.h"

namespace sonare {
struct DecodedInputData;
}

/// One option occurrence the parser accepted, in command-line order, recorded
/// as it was written rather than as it will be interpreted.
///
/// What an occurrence means -- its canonical name, whether it is repeatable,
/// the value a bare optional-value occurrence stands for -- comes from the
/// selected command's registry entry, and that entry is only resolvable once
/// the command token (and, for `project`, its subcommand) has been read. An
/// occurrence written before the command token has no spec to consult at the
/// moment it is parsed, so classifying it there makes an option's meaning
/// depend on its position: a pre-command `--set` was landing in `options` as a
/// last-one-wins scalar and never reaching `repeated_options`, leaving the
/// handler with zero assignments and an exit code of 0. The parser records what
/// it consumed; ArgParser::parse resolves the whole list once, at the end,
/// against the command it now knows.
struct CliOptionOccurrence {
  enum class Kind {
    Value,          ///< An explicit value was consumed from the command line.
    ImplicitValue,  ///< A bare optional-value occurrence; the spec supplies the value.
    Flag,           ///< A flag occurrence, or a bare short option.
    FlagOff,        ///< `--flag=false`, which cancels any earlier occurrence.
    MissingValue,   ///< A required value was absent; recorded so the key still exists.
  };

  /// The option name the parser read, without its leading dashes. A global
  /// option is recorded under its registry name, because the lexical scan has
  /// already resolved it against a command-independent list; every other
  /// occurrence keeps the spelling it was given, so resolution is the one place
  /// an alias is mapped onto its canonical name. A bare short option matching
  /// no spec keeps its dash and stays verbatim.
  std::string spelling;
  std::string value;
  Kind kind = Kind::Value;
};

struct CliArgs {
  // argv[0] as invoked; usage text names the binary that printed it.
  std::string program;
  std::string command;
  std::string input_file;
  std::string output_file;
  // Populated after the input has been decoded by the native CLI. This is
  // runtime metadata, not a user-facing option; zero means that no source
  // channel probe was available.
  int source_channels = 0;
  // Non-owning pointer to the one decoded input main() keeps until the handler returns.
  sonare::DecodedInputData* decoded_input = nullptr;
  bool json_output = false;
  bool quiet = false;
  bool help = false;

  int n_fft = sonare::constants::kDefaultNFft;
  int hop_length = sonare::constants::kDefaultHopLength;
  int n_mels = sonare::constants::kDefaultNMels;
  float fmin = 0.0f;
  float fmax = 0.0f;

  // Every option occurrence the parser accepted, in command-line order. This is
  // the parser's own record; `options` and `repeated_options` below are derived
  // from it once the command is known and are what handlers read.
  std::vector<CliOptionOccurrence> option_occurrences;
  std::map<std::string, std::string> options;
  // Every occurrence of a repeatable option, in command-line order. A
  // repeatable option also lands in `options` (last occurrence wins) so that
  // name-based lookups such as has() and the validators stay uniform, but the
  // occurrences must never be folded into one string: a `--set` value is
  // arbitrary JSON, so any separator a fold could pick is also a legal byte
  // inside the value.
  std::map<std::string, std::vector<std::string>> repeated_options;
  // Global DSP options are parsed into dedicated fields above, but their
  // spelling must still be validated against the selected command.
  std::vector<std::string> global_options;
  std::vector<std::string> positionals;
  std::vector<std::string> missing_value_options;

  float get_float(const std::string& k, float def) const;
  /// Reads a number at full double width, for an option backed by a `double` field.
  double get_double(const std::string& k, double def) const;
  int get_int(const std::string& k, int def) const;
  /// Reads an option backed by an `int64_t` field at full width.
  long long get_int64(const std::string& k, long long def) const;
  /// Reads an option backed by a C `uint32` field. Separate from @ref get_int
  /// because that one cannot express the upper half of the field's range, which
  /// left every seed above 2^31-1 unreachable from this front-end while the
  /// other surfaces accepted it.
  /// @throws sonare::SonareException(InvalidParameter) — CLI exit 3.
  unsigned get_uint32(const std::string& k, unsigned def) const;
  /// Reads an optional integer option and rejects a value outside
  /// [@p minimum, @p maximum].
  ///
  /// Handlers must not narrow a raw get_int result to an unsigned type: a
  /// negative value becomes a huge positive bound, which reads as a nonsensical
  /// threshold downstream and surfaces as a generic internal failure rather
  /// than a rejected parameter. Range checking belongs here, once, so the
  /// message names the option and the rejected value the same way for every
  /// command.
  /// @throws sonare::SonareException(InvalidParameter) — CLI exit 3.
  int get_int_in_range(const std::string& k, int minimum, int maximum, int def) const;
  /// Range-checked integer option with no usable default. Absent is rejected
  /// too: a command that cannot produce meaningful output without the option
  /// must fail rather than succeed with empty output.
  /// @throws sonare::SonareException(InvalidParameter) — CLI exit 3.
  int require_int_in_range(const std::string& k, int minimum, int maximum) const;
  bool has(const std::string& k) const;
  std::string get_string(const std::string& k, const std::string& def = "") const;
  /// Reads every occurrence of a repeatable option, in command-line order.
  /// Each element is one raw value exactly as it was given on the command
  /// line, so a value carrying its own commas stays intact.
  std::vector<std::string> get_string_list(const std::string& k) const;
};

/// One rejected invocation. `message` is empty when the invocation is valid.
///
/// Every refusal decided from the command line alone is a usage failure (exit 2),
/// reported before any input is read; the invalid-parameter code (3) is left to a
/// library refusal that needed the input.
struct CliValidationError {
  std::string message;

  bool empty() const noexcept { return message.empty(); }
};

/// The usage exit: a refusal decided from the command line alone, before any input is read.
inline constexpr int kCliExitUsage = 2;

/// Maps a core error to the stable native CLI exit-code contract.
int cli_exit_code_for_error(sonare::ErrorCode error) noexcept;

/// Maps a C ABI failure code to the same contract, through the core code it names.
int cli_exit_code_for_c_error(SonareError error) noexcept;

/// Maps any failure a command lets escape to the contract: a coded error by its code, a
/// CliUsageError to the usage exit, any other std::invalid_argument to InvalidParameter, and
/// everything else to Unknown.
int cli_exit_code_for_exception(const std::exception& error) noexcept;

class ArgParser {
 public:
  static CliArgs parse(int argc, char* argv[]);

 private:
  static bool try_parse_global_option(CliArgs& args, const std::string& arg, char* argv[], int& i,
                                      int argc);
  /// Consumes a value written against its short option, as in `-oout.wav`.
  /// Returns false for anything that is not a valued short option, so a bare
  /// short flag and a negative number keep the handling they already had.
  static bool try_parse_attached_short_option(CliArgs& args, const std::string& arg, char* argv[],
                                              int& i, int argc);
  static void parse_option(CliArgs& args, const std::string& key, char* argv[], int& i, int argc,
                           const std::string* inline_value = nullptr);
};

/// Parse-time argument errors use the CLI usage exit code (2), rather than the
/// handler-level invalid-parameter code.  Keep this distinct from
/// std::invalid_argument because handlers also use that exception for semantic
/// validation after parsing.
class CliUsageError final : public std::invalid_argument {
 public:
  explicit CliUsageError(const std::string& message) : std::invalid_argument(message) {}
};

/// Spells a structured field read through a named CLI value bag. @p internal_root is an optional
/// C/schema root to remove before prefixing the user's flag and key.
std::string cli_bag_subject(std::string_view flag, std::string_view key,
                            std::string_view internal_root = {});
/// "argument --<option>:", the subject every refusal of an option's value starts with.
std::string option_subject(const std::string& option);
/// The CLI's one numeric reader. Every refusal reads "<subject> must be a number",
/// "must be finite", "must be an integer" or "must be an integer in [lo, hi]",
/// without the typed text; the accepted grammar is decimal (no hex, no digit
/// separators, nothing after the number), the set the Python front-end reads.
/// @throws std::invalid_argument naming @p subject.
float parse_float_text(const std::string& subject, const std::string& value);
double parse_double_text(const std::string& subject, const std::string& value);
int parse_int_text(const std::string& subject, const std::string& value);
long long parse_int64_text(const std::string& subject, const std::string& value);

/// The readers above with an option's subject. Declared here rather than kept
/// file-local because the registry's value checks parse a candidate value the
/// same way the accessors do.
float parse_float_strict(const std::string& option, const std::string& value);
int parse_int_strict(const std::string& option, const std::string& value);
/// Widest integer the CLI parses. `parse_int_strict` refuses anything `int`
/// cannot hold, which is the right ceiling for the options a handler reads with
/// `get_int`, but it also put half of a uint32 field out of reach. An option
/// whose declared domain reaches above `INT_MAX` is parsed with this instead, so
/// the range is the domain's rather than the parser's.
long long parse_int64_strict(const std::string& option, const std::string& value);
/// The refusal of @p text as the comma-separated list of finite numbers (integers when
/// @p integral) that --@p option takes, or empty when it reads. An empty entry is skipped and a
/// list with no entry is refused; the typed text is never echoed. @p count, when given, receives
/// the number of entries read.
std::string number_list_refusal(const std::string& option, const std::string& text, bool integral,
                                size_t* count = nullptr);
/// The refusal of the repeated --set assignments (PATH=VALUE, an empty one skipped), or empty
/// when each reads: an assignment with no `=` or an empty left side is `invalid --set
/// assignment: X`, and a path with no segment is `empty --set path`.
std::string voice_set_refusal(const std::vector<std::string>& assignments);
/// One parsed `--edit NOTE.FIELD=VALUE`; only the member @p field names holds the value.
struct PolyphonicEdit {
  int note = 0;
  std::string field;
  float number = 0.0f;
  int integer = 0;
  bool flag = false;
};
/// Reads one `--edit` assignment: its shape, the note index, a known field and a value of the
/// field's type. What the analysis found (the note count) is not decidable here.
/// @throws std::invalid_argument naming `argument --edit`.
PolyphonicEdit parse_polyphonic_edit(const std::string& assignment);
/// The first refusal among the `--edit` assignments, or empty when each reads.
std::string polyphonic_edit_refusal(const std::vector<std::string>& assignments);
/// The token among @p tokens that @p value names. Every closed-set token flag is
/// read in any letter case and resolves to the library's own spelling here, so the
/// library below sees an exact token; nullopt when @p value names none of them.
std::optional<std::string> find_cli_token(std::string_view value,
                                          const std::vector<std::string>& tokens);
/// The CLI's one mode-name table: `major`/`maj`, `minor`/`min`/`m` and the five
/// church modes, case-insensitive. Every option naming a mode reads it.
/// @throws std::invalid_argument for a name outside the table.
sonare::Mode parse_mode_option(const std::string& value);

/// Every mode name the CLI reads, in the order a refusal lists them.
std::vector<std::string> cli_mode_names();
/// Reads the comma-separated integer numerators of --meter-candidates; an empty entry is skipped.
/// Only the shape is checked here: which numerators are acceptable, and how many, is the core's.
/// @throws std::invalid_argument naming the first entry that is not an integer.
std::vector<int> parse_meter_numerators(const std::string& text);
/// Reads a scale mask given as a decimal integer or as a mode name, the name
/// resolving to `scale_mask_for_mode` of the mode. The mask's range is the
/// option's domain, so an integer is returned as written.
/// @throws std::invalid_argument for text that is neither, naming @p option.
int parse_mode_mask_option(const std::string& option, const std::string& value);
/// Double-precision sibling of @ref parse_float_strict, for comparing a candidate
/// against a declared domain bound. A float cannot hold every integer a domain
/// may bound (2^32-1 rounds up past itself), which refused the top of a uint32
/// range the option was declared to accept. The scalar-type check has already
/// run by then, so an option whose values must fit a float has been narrowed.
double parse_double_strict(const std::string& option, const std::string& value);
