# Asks this machine's RubyGems which of the published platform gems of pico_phone
# $PICO_VERSION it considers installable here, and fails unless that is exactly the source gem
# and the one Linux gem built for this CPU and libc.
#
# A second installable Linux gem is what broke plain installs on musl before 0.10.1: RubyGems
# ranks every non-source platform equally when no version is given, so the glibc gem could win.
# This checks the cause rather than one install's outcome, which depends on the order of
# rubygems.org's index, so it also works for prereleases, which a plain install never picks.
#
# Usage: PICO_VERSION=<version> ruby check_installable_platforms.rb (Linux only)
version = Gem::Version.new(ENV.fetch("PICO_VERSION"))
list, = Gem::SpecFetcher.fetcher.available_specs(version.prerelease? ? :prerelease : :released)
tuples = list.values.flatten.select { |t| t.name == "pico_phone" && t.version == version }
# RubyGems 4.1 also lists the content-addressable variants, named by an 8-digit hash; they are
# selected by their own rules (and checked separately in release.yml), so leave them out.
published = tuples.map { |t| t.platform.to_s }.uniq.reject { |p| p.match?(/\A\h{8}\z/) }.sort
abort "   ERROR: no pico_phone #{version} found on #{Gem.sources.to_a.join(", ")}" if published.empty?

installable = published.select do |platform|
  next true if platform == Gem::Platform::RUBY

  if Gem::Platform.respond_to?(:match_gem?)
    Gem::Platform.match_gem?(Gem::Platform.new(platform), "pico_phone")
  else
    Gem::Platform.match(Gem::Platform.new(platform))
  end
end

local = Gem::Platform.local
expected = [Gem::Platform::RUBY, "#{local.cpu}-linux-#{local.version == "musl" ? "musl" : "gnu"}"].sort
puts "   published platforms: #{published.join(" ")}"
puts "   installable on #{local}: #{installable.join(" ")}"
abort "   ERROR: expected exactly #{expected.join(" ")}" unless installable == expected
