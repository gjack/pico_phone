#include <rice/rice.hpp>
#include <rice/stl.hpp>
#include <string.h>
#include <list>
#include <set>
#include <vector>
#include <phonenumbers/phonenumber.pb.h>
#include <phonenumbers/phonenumberutil.h>
#include <phonenumbers/shortnumberinfo.h>

// Ruby's regex engine (onigmo.h, pulled in via rice.hpp above) #defines UChar
// as unsigned char; ICU (pulled in transitively by the geocoding header)
// typedefs UChar as char16_t. We don't use Ruby's macro, so drop it before
// any ICU header is reachable.
#undef UChar
#include <phonenumbers/geocoding/phonenumber_offline_geocoder.h>
#include <phonenumbers/phonenumbermatcher.h>
#include <phonenumbers/phonenumbermatch.h>
#include "carrier_mapper.h"
#include "timezone_mapper.h"

#include <climits>

using namespace Rice;
using namespace i18n::phonenumbers;

static VALUE rb_cPhoneNumber;
static VALUE rb_cPhoneNumberMatch;
static VALUE rb_mPicoPhone;

size_t phone_number_size(const void *data) { return sizeof(PhoneNumber); }

void phone_number_free(void *data) {
  PhoneNumber *phone_number = static_cast<PhoneNumber *>(data);
  phone_number->~PhoneNumber();
  xfree(data);
}

static const rb_data_type_t phone_number_type = {
  .wrap_struct_name = "phone_number",
    .function =
        {
            .dmark = NULL,
            .dfree = phone_number_free,
            .dsize = phone_number_size,
        },
    .parent = NULL,
    .data = NULL,
    .flags = RUBY_TYPED_FREE_IMMEDIATELY,
};

VALUE rb_phone_number_alloc(VALUE self) {
  void *phone_number_data = ALLOC(PhoneNumber);
  PhoneNumber *phone_number = new (phone_number_data) PhoneNumber();
  phone_number = phone_number;

  return TypedData_Wrap_Struct(self, &phone_number_type, phone_number);
}

// True when the input could not be parsed. A successful parse always sets a
// country calling code; initialize clears the number when parsing fails, so a
// failed parse leaves none. Methods that describe the number return nil for it
// rather than formatting an empty number (which libphonenumber renders as
// "+00", "0", ...).
static bool parse_failed(VALUE self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  return !phone_number->has_country_code();
}

VALUE pico_phone_phone_number_parse(int argc, VALUE *argv, Object self) {
  return rb_class_new_instance(argc, argv, rb_cPhoneNumber);
}

void pico_phone_set_default_country(VALUE self, VALUE str_code) {
  if (RB_NIL_P(str_code)) {
    str_code = rb_str_new("ZZ", 2);
  }

  rb_ivar_set(self, rb_intern("@default_country"), str_code);
}

void pico_phone_set_default_extension_prefix(VALUE self, VALUE str_code) {
  if (RB_NIL_P(str_code)) {
    str_code = rb_str_new(";", 1);
  }

  rb_ivar_set(self, rb_intern("@default_extn_prefix"), str_code);
}

String pico_phone_get_default_country(Object self) {
  return self.iv_get("@default_country");
}

// Parses +str+, reading national-format digits as a number from +region+.
// Returns false when it can't be parsed.
static bool parse_phone_number_string(const std::string &str, const std::string &region, PhoneNumber *parsed_number) {
  if (region.empty() || str.empty()) {
    return false;
  }

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.ParseAndKeepRawInput(str, region, parsed_number) == PhoneNumberUtil::NO_PARSING_ERROR;
}

Object is_phone_number_possible(Object self, String str, String cc) {
  std::string phone_number = str.c_str();
  std::string country = cc.c_str();

  if (country.empty() || phone_number.empty()) {
    return Qnil;
  }

  PhoneNumber parsed_number;
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  auto result = phone_util.Parse(phone_number, country, &parsed_number);

  if (result == PhoneNumberUtil::NO_PARSING_ERROR && phone_util.IsPossibleNumber(parsed_number)) {
    return Qtrue;
  } else {
    return Qfalse;
  }
}

// PicoPhone.valid?: libphonenumber's IsValidNumber, which checks the number
// against its own region. default_country only says how to read national-format
// digits, so a valid number from another region is valid too.
Object pico_phone_is_valid_for_default_country(Object self, String phone_number) {
  String country = self.iv_get("@default_country");
  PhoneNumber parsed_number;

  if (!parse_phone_number_string(phone_number.c_str(), country.c_str(), &parsed_number)) {
    return Qfalse;
  }

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.IsValidNumber(parsed_number) ? Qtrue : Qfalse;
}

// PicoPhone.valid_for_country?: libphonenumber's IsValidNumberForRegion, so the
// number has to be valid for +country+ specifically ("ZZ" is never a match).
Object pico_phone_is_valid_for_country(Object self, String phone_number, String country) {
  PhoneNumber parsed_number;

  if (!parse_phone_number_string(phone_number.c_str(), country.c_str(), &parsed_number)) {
    return Qfalse;
  }

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.IsValidNumberForRegion(parsed_number, country.c_str()) ? Qtrue : Qfalse;
}

Object pico_phone_is_possible_for_default_country(Object self, String phone_number) {
  String country = self.iv_get("@default_country");
  return is_phone_number_possible(self, phone_number, country);
}

Object pico_phone_is_possible_for_country(Object self, String phone_number, String country) {
  return is_phone_number_possible(self, phone_number, country);
}

static Array regions_for_number(const PhoneNumber& number, bool strict) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  std::list<std::string> regions;
  phone_util.GetRegionCodesForCountryCallingCode(number.country_code(), &regions);

  Array result;

  // For the lenient (possible) check with a single region there is nothing to
  // disambiguate, so a length-only check is sufficient and preferable: it lets
  // possible_countries return the region for numbers that are the right length
  // but fail strict pattern validation (e.g. a digit transposition in a French
  // number still belongs to France). For ambiguous calling codes (+1, +7, +44,
  // …) we must use IsValidNumberForRegion to distinguish between the candidate
  // regions regardless of strictness, since IsPossibleNumber has no concept of
  // region and would accept every candidate region equally.
  if (!strict && regions.size() == 1) {
    if (phone_util.IsPossibleNumber(number)) {
      const auto& region = regions.front();
      result.push(Object(rb_str_new(region.c_str(), region.size())));
    }
    return result;
  }

  for (const auto& region : regions) {
    if (phone_util.IsValidNumberForRegion(number, region)) {
      result.push(Object(rb_str_new(region.c_str(), region.size())));
    }
  }
  return result;
}

Array pico_phone_supported_regions(Object self) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  std::set<std::string> regions;
  phone_util.GetSupportedRegions(&regions);

  Array result;
  for (const auto& region : regions) {
    result.push(Object(rb_str_new(region.c_str(), region.size())));
  }
  return result;
}

String pico_phone_convert_alpha_characters(Object self, String str) {
  std::string phone_str = str.c_str();
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  phone_util.ConvertAlphaCharactersInNumber(&phone_str);
  return rb_str_new(phone_str.c_str(), phone_str.size());
}

Object pico_phone_is_alpha_number(Object self, String str) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.IsAlphaNumber(str.c_str()) ? Qtrue : Qfalse;
}

int pico_phone_country_calling_code(Object self, String region) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.GetCountryCodeForRegion(std::string(region.c_str()));
}

static VALUE match_type_to_symbol(PhoneNumberUtil::MatchType match_type) {
  switch (match_type) {
    case PhoneNumberUtil::INVALID_NUMBER:  return rb_id2sym(rb_intern("invalid_number"));
    case PhoneNumberUtil::NO_MATCH:        return rb_id2sym(rb_intern("no_match"));
    case PhoneNumberUtil::SHORT_NSN_MATCH: return rb_id2sym(rb_intern("short_nsn_match"));
    case PhoneNumberUtil::NSN_MATCH:       return rb_id2sym(rb_intern("nsn_match"));
    case PhoneNumberUtil::EXACT_MATCH:     return rb_id2sym(rb_intern("exact_match"));
    default:                               return rb_id2sym(rb_intern("no_match"));
  }
}

Object pico_phone_number_match(Object self, String first, String second) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return match_type_to_symbol(phone_util.IsNumberMatchWithTwoStrings(first.c_str(), second.c_str()));
}

Object parsed_number_match_type(Object self, Object other) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  if (RTEST(rb_obj_is_kind_of(other, rb_cPhoneNumber))) {
    PhoneNumber *other_number;
    TypedData_Get_Struct(other, PhoneNumber, &phone_number_type, other_number);
    return match_type_to_symbol(phone_util.IsNumberMatch(*phone_number, *other_number));
  }

  VALUE other_val = other.value();
  std::string other_str(StringValuePtr(other_val), RSTRING_LEN(other_val));
  return match_type_to_symbol(phone_util.IsNumberMatchWithOneString(*phone_number, other_str));
}

static PhoneNumberMatcher::Leniency symbol_to_leniency(VALUE sym) {
  ID id = rb_to_id(sym);
  if (id == rb_intern("possible"))        return PhoneNumberMatcher::POSSIBLE;
  if (id == rb_intern("strict_grouping")) return PhoneNumberMatcher::STRICT_GROUPING;
  if (id == rb_intern("exact_grouping"))  return PhoneNumberMatcher::EXACT_GROUPING;
  return PhoneNumberMatcher::VALID;
}

Object phone_number_match_start(Object self) {
  return rb_ivar_get(self, rb_intern("@start"));
}

Object phone_number_match_end_index(Object self) {
  return rb_ivar_get(self, rb_intern("@end_index"));
}

Object phone_number_match_raw_string(Object self) {
  return rb_ivar_get(self, rb_intern("@raw_string"));
}

Object phone_number_match_number(Object self) {
  return rb_ivar_get(self, rb_intern("@number"));
}

VALUE pico_phone_find_numbers(int argc, VALUE *argv, VALUE self) {
  VALUE text, region, kwargs;
  rb_scan_args(argc, argv, "2:", &text, &region, &kwargs);

  ID kwarg_ids[1] = { rb_intern("leniency") };
  VALUE kwarg_vals[1];
  rb_get_kwargs(kwargs, kwarg_ids, 0, 1, kwarg_vals);

  PhoneNumberMatcher::Leniency leniency = PhoneNumberMatcher::VALID;
  if (kwarg_vals[0] != Qundef) {
    leniency = symbol_to_leniency(kwarg_vals[0]);
  }

  std::string text_str(StringValuePtr(text), RSTRING_LEN(text));
  std::string region_str(StringValuePtr(region), RSTRING_LEN(region));

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  PhoneNumberMatcher matcher(phone_util, text_str, region_str, leniency, INT_MAX);

  Array result;
  PhoneNumberMatch match;
  while (matcher.HasNext()) {
    matcher.Next(&match);

    int start_pos = match.start();
    int end_pos = match.end();
    std::string raw = match.raw_string();

    std::string e164;
    phone_util.Format(match.number(), PhoneNumberUtil::E164, &e164);
    VALUE num_args[1] = { rb_str_new(e164.c_str(), e164.size()) };
    VALUE number_obj = rb_class_new_instance(1, num_args, rb_cPhoneNumber);

    VALUE match_obj = rb_obj_alloc(rb_cPhoneNumberMatch);
    rb_ivar_set(match_obj, rb_intern("@start"), INT2FIX(start_pos));
    rb_ivar_set(match_obj, rb_intern("@end_index"), INT2FIX(end_pos));
    rb_ivar_set(match_obj, rb_intern("@raw_string"), rb_str_new(raw.c_str(), raw.size()));
    rb_ivar_set(match_obj, rb_intern("@number"), number_obj);

    result.push(Object(match_obj));
  }

  return result;
}

static const ShortNumberInfo& GetShortNumberInfo() {
  static ShortNumberInfo instance;
  return instance;
}

// PhoneNumberOfflineGeocoder lazily loads its area-code-to-description data
// one (country calling code, language) file at a time on first lookup, and
// caches each loaded file for the life of this instance -- unlike phonelib's
// extended data, nothing gets pulled into memory until it's actually queried.
static const PhoneNumberOfflineGeocoder& GetGeocoder() {
  static PhoneNumberOfflineGeocoder instance;
  return instance;
}

VALUE parsed_number_geo_name(int argc, VALUE *argv, VALUE self) {
  VALUE language;
  rb_scan_args(argc, argv, "01", &language);

  std::string language_code = RB_NIL_P(language)
    ? "en"
    : std::string(StringValuePtr(language), RSTRING_LEN(language));

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  Locale locale(language_code.c_str());
  std::string description = GetGeocoder().GetDescriptionForNumber(*phone_number, locale);

  // Descriptions come from libphonenumber's per-language data files and can contain
  // non-ASCII text (e.g. Japanese, accented Latin script) -- rb_str_new tags the
  // result ASCII-8BIT, which silently breaks == against a UTF-8 literal for any
  // non-ASCII content (7-bit-ASCII content is unaffected, since ASCII-8BIT and
  // UTF-8 are equality-compatible there, which is why this went unnoticed).
  return rb_utf8_str_new(description.c_str(), description.size());
}

// PhoneNumberCarrierMapper mirrors PhoneNumberOfflineGeocoder's lazy
// per-(prefix, language) file loading and caching -- see carrier_mapper.h.
static const PhoneNumberCarrierMapper& GetCarrierMapper() {
  static PhoneNumberCarrierMapper instance;
  return instance;
}

VALUE parsed_number_carrier_name(int argc, VALUE *argv, VALUE self) {
  VALUE language;
  rb_scan_args(argc, argv, "01", &language);

  std::string language_code = RB_NIL_P(language)
    ? "en"
    : std::string(StringValuePtr(language), RSTRING_LEN(language));

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  std::string name = GetCarrierMapper().GetNameForNumber(*phone_number, language_code);

  // See the matching comment in parsed_number_geo_name above -- same issue, same fix.
  return rb_utf8_str_new(name.c_str(), name.size());
}

// PhoneNumberTimeZonesMapper eagerly loads its single flat prefix table
// once at construction (unlike the geocoder/carrier mappers, there's no
// per-language dimension or lazy per-file loading to do here) -- see
// timezone_mapper.h.
static const PhoneNumberTimeZonesMapper& GetTimeZonesMapper() {
  static PhoneNumberTimeZonesMapper instance;
  return instance;
}

Array parsed_number_timezones(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  std::vector<std::string> zones = GetTimeZonesMapper().GetTimeZonesForNumber(*phone_number);

  Array result;
  for (const auto& zone : zones) {
    result.push(Object(rb_str_new(zone.c_str(), zone.size())));
  }
  return result;
}

Object pico_phone_is_emergency_number(Object self, String number, String region) {
  return GetShortNumberInfo().IsEmergencyNumber(number.c_str(), region.c_str()) ? Qtrue : Qfalse;
}

Object pico_phone_is_short_number_valid(Object self, String str, String region) {
  std::string number_str = str.c_str();
  std::string region_str = region.c_str();

  PhoneNumber parsed;
  if (PhoneNumberUtil::GetInstance()->Parse(number_str, region_str, &parsed) != PhoneNumberUtil::NO_PARSING_ERROR) {
    return Qfalse;
  }
  return GetShortNumberInfo().IsValidShortNumberForRegion(parsed, region_str) ? Qtrue : Qfalse;
}

Object pico_phone_short_number_cost(Object self, String str, String region) {
  std::string number_str = str.c_str();
  std::string region_str = region.c_str();

  PhoneNumber parsed;
  if (PhoneNumberUtil::GetInstance()->Parse(number_str, region_str, &parsed) != PhoneNumberUtil::NO_PARSING_ERROR) {
    return rb_id2sym(rb_intern("unknown_cost"));
  }

  VALUE cost;
  switch (GetShortNumberInfo().GetExpectedCostForRegion(parsed, region_str)) {
    case ShortNumberInfo::TOLL_FREE:
      cost = rb_intern("toll_free");
      break;
    case ShortNumberInfo::STANDARD_RATE:
      cost = rb_intern("standard_rate");
      break;
    case ShortNumberInfo::PREMIUM_RATE:
      cost = rb_intern("premium_rate");
      break;
    default:
      cost = rb_intern("unknown_cost");
      break;
  }
  return rb_id2sym(cost);
}

Array pico_phone_possible_countries_for_string(Object self, String str) {
  std::string phone_number_str = str.c_str();
  if (phone_number_str.empty()) return Array();

  PhoneNumber parsed_number;
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  auto parse_result = phone_util.Parse(phone_number_str, "ZZ", &parsed_number);
  if (parse_result != PhoneNumberUtil::NO_PARSING_ERROR) return Array();

  return regions_for_number(parsed_number, false);
}

Array pico_phone_valid_countries_for_string(Object self, String str) {
  std::string phone_number_str = str.c_str();
  if (phone_number_str.empty()) return Array();

  PhoneNumber parsed_number;
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  auto parse_result = phone_util.Parse(phone_number_str, "ZZ", &parsed_number);
  if (parse_result != PhoneNumberUtil::NO_PARSING_ERROR) return Array();

  return regions_for_number(parsed_number, true);
}

Object parsed_number_possible_with_reason(Object self) {
  if (rb_ivar_defined(self, rb_intern("@possible_with_reason"))) {
    return rb_iv_get(self, "@possible_with_reason");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  VALUE reason;
  switch (phone_util.IsPossibleNumberWithReason(*phone_number)) {
    case PhoneNumberUtil::IS_POSSIBLE:
      reason = rb_intern("is_possible");
      break;
    case PhoneNumberUtil::IS_POSSIBLE_LOCAL_ONLY:
      reason = rb_intern("is_possible_local_only");
      break;
    case PhoneNumberUtil::TOO_SHORT:
      reason = rb_intern("too_short");
      break;
    case PhoneNumberUtil::TOO_LONG:
      reason = rb_intern("too_long");
      break;
    case PhoneNumberUtil::INVALID_COUNTRY_CODE:
      reason = rb_intern("invalid_country_code");
      break;
    case PhoneNumberUtil::INVALID_LENGTH:
      reason = rb_intern("invalid_length");
      break;
    default:
      reason = rb_intern("unknown");
      break;
  }
  return rb_iv_set(self, "@possible_with_reason", rb_id2sym(reason));
}

Object parsed_number_geographical(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.IsNumberGeographical(*phone_number) ? Qtrue : Qfalse;
}

Object parsed_number_can_be_internationally_dialled(Object self) {
  if (parse_failed(self)) return Qfalse;

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.CanBeInternationallyDialled(*phone_number) ? Qtrue : Qfalse;
}

VALUE phone_number_nullify_ivars(Object self) {
  rb_iv_set(self, "@input_country", Qnil);
  rb_iv_set(self, "@possible", Qfalse);
  rb_iv_set(self, "@valid", Qfalse);
  rb_iv_set(self, "@type", Qnil);
  rb_iv_set(self, "@national", Qnil);
  rb_iv_set(self, "@international", Qnil);
  rb_iv_set(self, "@e164", Qnil);
  rb_iv_set(self, "@country_code", Qnil);
  rb_iv_set(self, "@country", Qnil);
  rb_iv_set(self, "@area_code", Qnil);
  rb_iv_set(self, "@local_number", Qnil);
  rb_iv_set(self, "@original_format", Qnil);
  rb_iv_set(self, "@raw_national", Qnil);
  rb_iv_set(self, "@possible_with_reason", Qnil);

  return Qtrue;
}

VALUE phone_number_initialize(int argc, VALUE *argv, VALUE self) {
  VALUE str;
  VALUE input_country;

  rb_scan_args(argc, argv, "11", &str, &input_country);
  rb_iv_set(self, "@input_country", input_country);
  rb_iv_set(self, "@original", str);

  if (RB_NIL_P(input_country)) {
    input_country = rb_iv_get(rb_mPicoPhone, "@default_country");
  }

  if (RB_FIXNUM_P(str)) {
    str = rb_fix2str(str, 10);
  } else if (!RB_TYPE_P(str, T_STRING)) {
    return phone_number_nullify_ivars(self);
  }

  PhoneNumber *phone_number;

  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  std::string phone_number_value(StringValuePtr(str), RSTRING_LEN(str));
  std::string country(StringValuePtr(input_country), RSTRING_LEN(input_country));

  PhoneNumber parsed_number;

  auto result = phone_util.ParseAndKeepRawInput(phone_number_value, country, &parsed_number);

  if (result != PhoneNumberUtil::NO_PARSING_ERROR) {
    phone_number_nullify_ivars(self);
    parsed_number.Clear();
  }

  phone_number->Swap(&parsed_number);

  return self;
}

Object is_parsed_phone_number_possible(Object self) {
  if (rb_ivar_defined(self, rb_intern("@possible"))) {
    return rb_iv_get(self, "@possible");
  }

  PhoneNumber *phone_number;

  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  if (phone_util.IsPossibleNumber(*phone_number)) {
    return rb_iv_set(self, "@possible", Qtrue);
  } else {
    return rb_iv_set(self, "@possible", Qfalse);
  }
}

Object is_parsed_phone_number_impossible(Object self) {
  return (bool) is_parsed_phone_number_possible(self) ? Qfalse : Qtrue;
}

// PhoneNumber#valid?: libphonenumber's IsValidNumber, which checks the number
// against its own region. The region given to parse (or default_country) only
// said how to read national-format digits; valid_for_country? is the check
// against a specific region.
Object is_parsed_phone_number_valid(Object self) {
  if (rb_ivar_defined(self, rb_intern("@valid"))) {
    return rb_iv_get(self, "@valid");
  }

  if (parse_failed(self)) {
    return rb_iv_set(self, "@valid", Qfalse);
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return rb_iv_set(self, "@valid", phone_util.IsValidNumber(*phone_number) ? Qtrue : Qfalse);
}

Object is_parsed_phone_number_invalid(Object self) {
  return (bool) is_parsed_phone_number_valid(self) ? Qfalse : Qtrue;
}

static VALUE phone_number_type_to_symbol(PhoneNumberUtil::PhoneNumberType type) {
  switch (type) {
    case PhoneNumberUtil::FIXED_LINE:          return rb_id2sym(rb_intern("fixed_line"));
    case PhoneNumberUtil::MOBILE:              return rb_id2sym(rb_intern("mobile"));
    case PhoneNumberUtil::FIXED_LINE_OR_MOBILE:return rb_id2sym(rb_intern("fixed_line_or_mobile"));
    case PhoneNumberUtil::TOLL_FREE:           return rb_id2sym(rb_intern("toll_free"));
    case PhoneNumberUtil::PREMIUM_RATE:        return rb_id2sym(rb_intern("premium_rate"));
    case PhoneNumberUtil::SHARED_COST:         return rb_id2sym(rb_intern("shared_cost"));
    case PhoneNumberUtil::VOIP:                return rb_id2sym(rb_intern("voip"));
    case PhoneNumberUtil::PERSONAL_NUMBER:     return rb_id2sym(rb_intern("personal_number"));
    case PhoneNumberUtil::PAGER:               return rb_id2sym(rb_intern("pager"));
    case PhoneNumberUtil::UAN:                 return rb_id2sym(rb_intern("uan"));
    case PhoneNumberUtil::VOICEMAIL:           return rb_id2sym(rb_intern("voicemail"));
    default:                                   return rb_id2sym(rb_intern("unknown"));
  }
}

static PhoneNumberUtil::PhoneNumberType symbol_to_phone_number_type(VALUE sym) {
  ID id = rb_to_id(sym);
  if (id == rb_intern("fixed_line"))           return PhoneNumberUtil::FIXED_LINE;
  if (id == rb_intern("mobile"))               return PhoneNumberUtil::MOBILE;
  if (id == rb_intern("fixed_line_or_mobile")) return PhoneNumberUtil::FIXED_LINE_OR_MOBILE;
  if (id == rb_intern("toll_free"))            return PhoneNumberUtil::TOLL_FREE;
  if (id == rb_intern("premium_rate"))         return PhoneNumberUtil::PREMIUM_RATE;
  if (id == rb_intern("shared_cost"))          return PhoneNumberUtil::SHARED_COST;
  if (id == rb_intern("voip"))                 return PhoneNumberUtil::VOIP;
  if (id == rb_intern("personal_number"))      return PhoneNumberUtil::PERSONAL_NUMBER;
  if (id == rb_intern("pager"))                return PhoneNumberUtil::PAGER;
  if (id == rb_intern("uan"))                  return PhoneNumberUtil::UAN;
  if (id == rb_intern("voicemail"))            return PhoneNumberUtil::VOICEMAIL;
  return PhoneNumberUtil::UNKNOWN;
}

Object parsed_phone_type(Object self) {
  if (rb_ivar_defined(self, rb_intern("@type"))) {
    return rb_iv_get(self, "@type");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return rb_iv_set(self, "@type", phone_number_type_to_symbol(phone_util.GetNumberType(*phone_number)));
}

static inline String format_parsed_phone_number(Object self, PhoneNumberUtil::PhoneNumberFormat selected_format, bool full_format = false) {
  PhoneNumber *phone_number;

  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  PhoneNumber copied_proto(*phone_number);

  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  std::string formatted_phone_number;
  String extension_prefix = rb_iv_get(rb_mPicoPhone, "@default_extn_prefix");

  // if the phone number has an extension
  // remove it so it's not part of formatting
  if (phone_number->has_extension()) {
    copied_proto.clear_extension();
  }

  phone_util.Format(copied_proto, selected_format, &formatted_phone_number);

  return (full_format && phone_number->has_extension()) ? formatted_phone_number.append(extension_prefix.c_str()).append(phone_number->extension()) : formatted_phone_number;
}

Object format_parsed_number_national(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@national"))) {
    return rb_iv_get(self, "@national");
  }

  return rb_iv_set(self, "@national", format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::NATIONAL));
}

Object format_parsed_number_full_national(Object self) {
  if (parse_failed(self)) return Qnil;

  return format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::NATIONAL, true);
}

Object format_parsed_number_raw_national(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@raw_national"))) {
    return rb_iv_get(self, "@raw_national");
  }

  PhoneNumber *phone_number;
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  std::string national_number;
  phone_util.GetNationalSignificantNumber(*phone_number, &national_number);

  return rb_iv_set(self, "@raw_national", rb_str_new(national_number.c_str(), national_number.size()));
}

Object format_parsed_international(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@international"))) {
    return rb_iv_get(self, "@international");
  }
  return rb_iv_set(self, "@international", format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::INTERNATIONAL));
}

Object format_parsed_full_international(Object self) {
  if (parse_failed(self)) return Qnil;

  return format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::INTERNATIONAL, true);
}

Object format_parsed_number_raw_international(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@raw_international"))) {
    return rb_iv_get(self, "@raw_international");
  }

  String formatted;

  if (rb_ivar_defined(self, rb_intern("@e164"))) {
    formatted = rb_iv_get(self, "@e164");
  } else {
    formatted = format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::E164);
  }

  std::string formatted_raw = formatted.str().erase(0, 1);

  return rb_iv_set(self, "@raw_international", (String) formatted_raw);
}

Object format_parsed_number_e164(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@e164"))) {
    return rb_iv_get(self, "@e164");
  }
  return rb_iv_set(self, "@e164", format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::E164));
}

Object format_parsed_number_full_e164(Object self) {
  if (parse_failed(self)) return Qnil;

  return format_parsed_phone_number(self, PhoneNumberUtil::PhoneNumberFormat::E164, true);
}

Object format_parsed_number_in_original_format(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@original_format"))) {
    return rb_iv_get(self, "@original_format");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  VALUE input_country = rb_iv_get(self, "@input_country");
  if (RB_NIL_P(input_country)) {
    input_country = rb_iv_get(rb_mPicoPhone, "@default_country");
  }
  std::string region(StringValuePtr(input_country), RSTRING_LEN(input_country));

  std::string formatted;
  phone_util.FormatInOriginalFormat(*phone_number, region, &formatted);
  return rb_iv_set(self, "@original_format", rb_str_new(formatted.c_str(), formatted.size()));
}

Object format_parsed_number_out_of_country(Object self, String calling_from) {
  if (parse_failed(self)) return Qnil;

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  std::string formatted;
  phone_util.FormatOutOfCountryCallingNumber(*phone_number, calling_from.c_str(), &formatted);
  return rb_str_new(formatted.c_str(), formatted.size());
}

Object format_parsed_number_mobile_dialing(Object self, String calling_from) {
  if (parse_failed(self)) return Qnil;

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  std::string formatted;
  phone_util.FormatNumberForMobileDialing(*phone_number, calling_from.c_str(), true, &formatted);
  return rb_str_new(formatted.c_str(), formatted.size());
}

Object parsed_phone_number_has_extension(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  return phone_number->has_extension() ? Qtrue : Qfalse;
}

// Returns the extension for the parsed phone number according to the pattern in
// libphonenumber library https://github.com/google/libphonenumber/blob/424617599369e7adba8a5d1509b910d9ce2e3e44/cpp/src/phonenumbers/phonenumberutil.cc#L220
String parsed_number_extension(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  if (phone_number->has_extension()) {
    return phone_number->extension();
  } else {
    return String("");
  }
}

Object parsed_number_country_code(Object self) {
  if (rb_ivar_defined(self, rb_intern("@country_code"))) {
    return rb_iv_get(self, "@country_code");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);

  int code = phone_number->country_code();

  return rb_iv_set(self, "@country_code", INT2FIX(code));
}

// The region the number belongs to, as libphonenumber's GetRegionCodeForNumber
// reports it. The region given to parse only says how to read national-format
// digits, so it doesn't decide this: "+61435582008" parsed with "US" is "AU",
// and "2042345678" parsed with "US" is "CA". libphonenumber reports "ZZ" when it
// can't tell (an invalid number whose calling code several regions share), which
// is returned as nil, the same as for input that couldn't be parsed.
//
// libphonenumber "only guarantees correct results for valid, full numbers": a
// calling code used by a single region gives that region without checking the
// digits, so an invalid "+3312345" is still "FR".
Object parsed_number_country(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@country"))) {
    return rb_iv_get(self, "@country");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  std::string country;
  phone_util.GetRegionCodeForNumber(*phone_number, &country);

  if (country.empty() || country == "ZZ") {
    return rb_iv_set(self, "@country", Qnil);
  }
  return rb_iv_set(self, "@country", rb_str_new(country.c_str(), country.size()));
}

Object parsed_number_area_code(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@area_code"))) {
    return rb_iv_get(self, "@area_code");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  std::string national_significant_number;
  std::string area_code;
  int area_code_size = phone_util.GetLengthOfGeographicalAreaCode(*phone_number);

  if (area_code_size > 0) {
    phone_util.GetNationalSignificantNumber(*phone_number, &national_significant_number);
    area_code = national_significant_number.substr(0, area_code_size);
  } else {
    area_code = "";
  }

  return rb_iv_set(self, "@area_code", rb_str_new(area_code.c_str(), area_code.size()));
}

Object parsed_number_local_number(Object self) {
  if (parse_failed(self)) return Qnil;

  if (rb_ivar_defined(self, rb_intern("@local_number"))) {
    return rb_iv_get(self, "@local_number");
  }

  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  std::string national_significant_number;
  phone_util.GetNationalSignificantNumber(*phone_number, &national_significant_number);

  int area_code_length = phone_util.GetLengthOfGeographicalAreaCode(*phone_number);
  std::string local = area_code_length > 0
    ? national_significant_number.substr(area_code_length)
    : national_significant_number;

  return rb_iv_set(self, "@local_number", rb_str_new(local.c_str(), local.size()));
}

Object parsed_number_valid_for_country(Object self, String country) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  return phone_util.IsValidNumberForRegion(*phone_number, country.c_str()) ? Qtrue : Qfalse;
}

Object parsed_number_invalid_for_country(Object self, String country) {
  return RTEST(parsed_number_valid_for_country(self, country)) ? Qfalse : Qtrue;
}

Object parsed_number_original(Object self) {
  return rb_iv_get(self, "@original");
}

Object parsed_number_to_s(Object self) {
  if (RTEST(is_parsed_phone_number_valid(self))) {
    return format_parsed_number_e164(self);
  }
  VALUE original = rb_iv_get(self, "@original");
  return RB_NIL_P(original) ? Object(rb_str_new("", 0)) : Object(original);
}

Array parsed_number_possible_countries(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  return regions_for_number(*phone_number, false);
}

Array parsed_number_valid_countries(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  return regions_for_number(*phone_number, true);
}

Array pico_phone_supported_types_for_region(Object self, String region) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  std::set<PhoneNumberUtil::PhoneNumberType> types;
  phone_util.GetSupportedTypesForRegion(region.c_str(), &types);

  Array result;
  for (const auto& type : types) {
    result.push(Object(phone_number_type_to_symbol(type)));
  }
  return result;
}

Object pico_phone_example_number(Object self, String region) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  PhoneNumber example;
  if (!phone_util.GetExampleNumber(region.c_str(), &example)) return Qnil;

  std::string formatted;
  phone_util.Format(example, PhoneNumberUtil::E164, &formatted);
  VALUE args[1] = { rb_str_new(formatted.c_str(), formatted.size()) };
  return rb_class_new_instance(1, args, rb_cPhoneNumber);
}

Object pico_phone_example_number_for_type(Object self, String region, Object type_sym) {
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  PhoneNumber example;
  PhoneNumberUtil::PhoneNumberType type = symbol_to_phone_number_type(type_sym);
  if (!phone_util.GetExampleNumberForType(region.c_str(), type, &example)) return Qnil;

  std::string formatted;
  phone_util.Format(example, PhoneNumberUtil::E164, &formatted);
  VALUE args[1] = { rb_str_new(formatted.c_str(), formatted.size()) };
  return rb_class_new_instance(1, args, rb_cPhoneNumber);
}

Object parsed_number_possible_for_type(Object self, Object type_sym) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());
  PhoneNumberUtil::PhoneNumberType type = symbol_to_phone_number_type(type_sym);
  return phone_util.IsPossibleNumberForType(*phone_number, type) ? Qtrue : Qfalse;
}

Object parsed_number_truncate(Object self) {
  PhoneNumber *phone_number;
  TypedData_Get_Struct(self, PhoneNumber, &phone_number_type, phone_number);
  const PhoneNumberUtil &phone_util(*PhoneNumberUtil::GetInstance());

  // TruncateTooLongNumber returns true for already-valid numbers without
  // modifying them. Guard so callers get nil for the "nothing to do" case.
  if (phone_util.IsValidNumber(*phone_number)) return Qnil;

  PhoneNumber copy(*phone_number);
  if (!phone_util.TruncateTooLongNumber(&copy)) return Qnil;

  std::string formatted;
  phone_util.Format(copy, PhoneNumberUtil::E164, &formatted);
  VALUE args[1] = { rb_str_new(formatted.c_str(), formatted.size()) };
  return rb_class_new_instance(1, args, rb_cPhoneNumber);
}

extern "C"
void Init_pico_phone() {
  rb_mPicoPhone = define_module("PicoPhone")
    .define_singleton_method("default_country", &pico_phone_get_default_country)
    .define_singleton_method("valid?", &pico_phone_is_valid_for_default_country)
    .define_singleton_method("valid_for_country?", &pico_phone_is_valid_for_country)
    .define_singleton_method("possible?", &pico_phone_is_possible_for_default_country)
    .define_singleton_method("possible_for_country?", &pico_phone_is_possible_for_country)
    .define_singleton_method("possible_countries", &pico_phone_possible_countries_for_string)
    .define_singleton_method("valid_countries", &pico_phone_valid_countries_for_string)
    .define_singleton_method("supported_regions", &pico_phone_supported_regions)
    .define_singleton_method("convert_alpha_characters", &pico_phone_convert_alpha_characters)
    .define_singleton_method("alpha_number?", &pico_phone_is_alpha_number)
    .define_singleton_method("number_match", &pico_phone_number_match)
    .define_singleton_method("emergency_number?", &pico_phone_is_emergency_number)
    .define_singleton_method("short_number_valid?", &pico_phone_is_short_number_valid)
    .define_singleton_method("short_number_cost", &pico_phone_short_number_cost)
    .define_singleton_method("supported_types_for_region", &pico_phone_supported_types_for_region)
    .define_singleton_method("example_number", &pico_phone_example_number)
    .define_singleton_method("example_number_for_type", &pico_phone_example_number_for_type)
    .define_singleton_method("country_calling_code", &pico_phone_country_calling_code);

    rb_define_singleton_method(rb_mPicoPhone, "find_numbers", reinterpret_cast<VALUE (*)(...)>(pico_phone_find_numbers), -1);

    rb_define_module_function(rb_mPicoPhone, "default_country=", reinterpret_cast<VALUE (*)(...)>(pico_phone_set_default_country), 1);
    rb_define_module_function(rb_mPicoPhone, "default_extension_prefix=", reinterpret_cast<VALUE (*)(...)>(pico_phone_set_default_extension_prefix), 1);
    rb_define_singleton_method(rb_mPicoPhone, "parse", reinterpret_cast<VALUE (*)(...)>(pico_phone_phone_number_parse), -1);
    rb_ivar_set(rb_mPicoPhone, rb_intern("@default_country"), rb_str_new("ZZ", 2));
    rb_ivar_set(rb_mPicoPhone, rb_intern("@default_extn_prefix"), rb_str_new(";", 1));

  rb_cPhoneNumber = define_class_under(rb_mPicoPhone, "PhoneNumber")
    .define_method("possible?", &is_parsed_phone_number_possible)
    .define_method("impossible?", &is_parsed_phone_number_impossible)
    .define_method("valid?", &is_parsed_phone_number_valid)
    .define_method("invalid?", &is_parsed_phone_number_invalid)
    .define_method("type", &parsed_phone_type)
    .define_method("national", &format_parsed_number_national)
    .define_method("international", &format_parsed_international)
    .define_method("e164", &format_parsed_number_e164)
    .define_method("extension", &parsed_number_extension)
    .define_method("has_extension?", &parsed_phone_number_has_extension)
    .define_method("full_national", &format_parsed_number_full_national)
    .define_method("full_international", &format_parsed_full_international)
    .define_method("full_e164", &format_parsed_number_full_e164)
    .define_method("format_in_original_format", &format_parsed_number_in_original_format)
    .define_method("out_of_country_format", &format_parsed_number_out_of_country)
    .define_method("mobile_dialing_format", &format_parsed_number_mobile_dialing)
    .define_method("country_code", &parsed_number_country_code)
    .define_method("country", &parsed_number_country)
    .define_method("area_code", &parsed_number_area_code)
    .define_method("local_number", &parsed_number_local_number)
    .define_method("valid_for_country?", &parsed_number_valid_for_country)
    .define_method("invalid_for_country?", &parsed_number_invalid_for_country)
    .define_method("original", &parsed_number_original)
    .define_method("to_s", &parsed_number_to_s)
    .define_method("raw_national", &format_parsed_number_raw_national)
    .define_method("raw_international", &format_parsed_number_raw_international)
    .define_method("possible_countries", &parsed_number_possible_countries)
    .define_method("valid_countries", &parsed_number_valid_countries)
    .define_method("possible_with_reason", &parsed_number_possible_with_reason)
    .define_method("geographical?", &parsed_number_geographical)
    .define_method("can_be_internationally_dialled?", &parsed_number_can_be_internationally_dialled)
    .define_method("possible_for_type?", &parsed_number_possible_for_type)
    .define_method("timezones", &parsed_number_timezones)
    .define_method("truncate", &parsed_number_truncate)
    .define_method("match_type", &parsed_number_match_type);

    rb_cPhoneNumberMatch = define_class_under(rb_mPicoPhone, "PhoneNumberMatch")
      .define_method("start", &phone_number_match_start)
      .define_method("end_index", &phone_number_match_end_index)
      .define_method("raw_string", &phone_number_match_raw_string)
      .define_method("number", &phone_number_match_number);

    rb_define_alloc_func(rb_cPhoneNumber, rb_phone_number_alloc);
    rb_define_method(rb_cPhoneNumber, "initialize", reinterpret_cast<VALUE (*)(...)>(phone_number_initialize), -1);
    rb_define_method(rb_cPhoneNumber, "geo_name", reinterpret_cast<VALUE (*)(...)>(parsed_number_geo_name), -1);
    rb_define_method(rb_cPhoneNumber, "carrier_name", reinterpret_cast<VALUE (*)(...)>(parsed_number_carrier_name), -1);
}
