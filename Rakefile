# frozen_string_literal: true

require "bundler/gem_tasks"
require 'rake/extensiontask'

begin
  require "rspec/core/rake_task"
  RSpec::Core::RakeTask.new(:spec) do |t|
    t.pattern = "spec/*_spec.rb"
    t.verbose = false
  end
rescue LoadError
end

gemspec = Gem::Specification.load('pico_phone.gemspec')

Rake::ExtensionTask.new("pico_phone", gemspec) do |ext|
  ext.source_pattern = "*.{cpp,cc}"
  ext.ext_dir = 'ext/pico_phone'
  ext.lib_dir = 'lib/pico_phone'
end

task default: [:compile, :spec]

namespace :bench do
  desc "Compare pico_phone vs phonelib throughput (requires: bundle install)"
  task :speed do
    ruby "bench/speed.rb"
  end

  desc "Compare pico_phone vs phonelib peak memory (requires: bundle install)"
  task :memory do
    ruby "bench/memory.rb"
  end
end

desc "Run all benchmarks"
task bench: %w[bench:speed bench:memory]

desc "Build static dependencies for native gem builds (idempotent, Ruby-version independent)"
task "native:deps" do
  sh "bash ext/pico_phone/build_deps.sh"
end

# Ruby's C-extension ABI is only guaranteed stable within a major series (e.g. all of 3.x), not
# across major boundaries (Ruby 4.0 intentionally broke ABI compatibility with 3.x). So a native
# gem needs one compiled binary per major series, built with the OLDEST minor that series supports
# — "old build, new runtime" is the direction Ruby's ABI promise reliably covers. Each binary is
# staged under lib/pico_phone/<major.minor>/ (matching the Ruby that compiled it) rather than the
# unconditional flat path, so a fat gem can carry one binary per series and lib/pico_phone.rb's
# loader can pick the right one at require time.
desc "Compile the native extension for the currently active Ruby and stage it into its ABI-series bucket"
task "native:compile" => "native:deps" do
  ENV["PICO_PHONE_NATIVE_BUILD"] = "1"
  Rake::Task["compile"].invoke

  dlext = RbConfig::CONFIG["DLEXT"]
  abi = RUBY_VERSION.split(".").first(2).join(".")
  bucket_dir = "lib/pico_phone/#{abi}"
  mkdir_p bucket_dir
  cp "lib/pico_phone/pico_phone.#{dlext}", "#{bucket_dir}/pico_phone.#{dlext}"

  puts "\nStaged native extension for Ruby ABI series #{abi} at #{bucket_dir}/pico_phone.#{dlext}"
end

# The platform a native gem built on this machine is published for. Linux gems name their libc
# on both sides: on a musl system, RubyGems before 4.1 counts a plain "<cpu>-linux" gem as
# installable alongside the "<cpu>-linux-musl" one, and a `gem install` without a version can
# then pick the glibc gem, which fails to load there. RubyGems never offers a "-linux-gnu" gem on
# musl, and it matches "-linux-gnu" on glibc from 3.3.22 on, older than the RubyGems any
# supported Ruby ships.
def native_platform
  if RUBY_PLATFORM.include?("darwin")
    "arm64-darwin"
  elsif RUBY_PLATFORM.include?("musl")
    "#{RbConfig::CONFIG['host_cpu']}-linux-musl"
  else
    "#{RbConfig::CONFIG['host_cpu']}-linux-gnu"
  end
end

desc "Package every currently-staged per-ABI-series binary for this platform into one native gem"
task "native:package" do
  require "rubygems/package"

  platform_str = native_platform

  dlext = RbConfig::CONFIG["DLEXT"]
  bucket_files = Dir.glob("lib/pico_phone/*/pico_phone.#{dlext}").sort
  if bucket_files.empty?
    abort "No compiled binaries found under lib/pico_phone/*/ — run native:compile (once per target Ruby) first"
  end

  # Limit the fat gem to the Ruby series it actually carries binaries for. lib/pico_phone.rb only
  # loads an exact-match bucket, so on any other Ruby (3.0 today, 4.1 once it ships) this gem
  # could only fail with a LoadError. Capped, RubyGems/Bundler skip it on those Rubies and fall
  # back to the source gem, which compiles against the local Ruby.
  abis = bucket_files.map { |f| Gem::Version.new(File.basename(File.dirname(f))) }.sort
  next_minor = Gem::Version.new("#{abis.last.segments[0]}.#{abis.last.segments[1] + 1}")

  native_spec = gemspec.dup
  native_spec.platform = Gem::Platform.new(platform_str)
  native_spec.required_ruby_version = [">= #{abis.first}", "< #{next_minor}.dev"]
  native_spec.extensions = []
  native_spec.files = (gemspec.files + bucket_files).uniq

  mkdir_p "pkg"
  gem_filename = Gem::Package.build(native_spec)
  mv gem_filename, "pkg/#{gem_filename}"

  built_abis = bucket_files.map { |f| File.basename(File.dirname(f)) }
  puts "\nBuilt pkg/#{gem_filename} with binaries for Ruby ABI series: #{built_abis.join(', ')} " \
       "(required_ruby_version #{native_spec.required_ruby_version})"
end

desc "Build a native gem for the current platform using only the currently active Ruby " \
     "(local single-Ruby dev convenience; CI instead runs native:compile once per target Ruby, " \
     "then native:package once)"
task "native:build" => ["native:compile", "native:package"]

# RubyGems/Bundler 4.1.0 added content-addressable gems -- one small gem per Ruby ABI, named by
# a content hash, instead of native:package's single fat gem carrying every supported ABI. A
# content-addressable spec must declare a non-Ruby platform and pin required_ruby_version to a
# single ABI ("~> X.Y.0"), so each staged bucket gets packaged separately rather than merged.
#
# Releases publish both: the fat gem (native:package, into pkg/) for every client, and these
# (into pkg/ca/, kept apart so pkg/pico_phone-*.gem globs only ever match the fat gem). Each CA
# gem declares required_rubygems_version >= 4.1.0.a, so older clients never select one and keep
# resolving to the fat gem.
#
# RubyGems 4.1 itself needs Ruby >= 3.2, so a CA gem for an older ABI could never be installed:
# those buckets are skipped here and remain covered by the fat gem only.
CA_MIN_RUBY_ABI = Gem::Version.new("3.2")

desc "Package every currently-staged per-ABI-series binary (Ruby >= #{CA_MIN_RUBY_ABI}) into its " \
     "own content-addressable gem under pkg/ca/ (requires RubyGems >= 4.1.0)"
task "native:package_ca" do
  require "rubygems/package"

  if Gem::Version.new(Gem::VERSION) < Gem::Version.new("4.1.0")
    abort "Content-addressable gems require RubyGems >= 4.1.0 (found #{Gem::VERSION}). " \
          "Run `gem update --system`."
  end

  platform_str = native_platform

  dlext = RbConfig::CONFIG["DLEXT"]
  bucket_files = Dir.glob("lib/pico_phone/*/pico_phone.#{dlext}").sort
  if bucket_files.empty?
    abort "No compiled binaries found under lib/pico_phone/*/ — run native:compile (once per target Ruby) first"
  end

  skipped, bucket_files = bucket_files.partition do |f|
    Gem::Version.new(File.basename(File.dirname(f))) < CA_MIN_RUBY_ABI
  end
  skipped.each do |f|
    puts "Skipping Ruby ABI #{File.basename(File.dirname(f))}: RubyGems 4.1 needs Ruby >= #{CA_MIN_RUBY_ABI} " \
         "(the fat gem still covers it)"
  end
  abort "No Ruby >= #{CA_MIN_RUBY_ABI} binaries staged under lib/pico_phone/*/" if bucket_files.empty?

  mkdir_p "pkg/ca"
  bucket_files.each do |bucket_file|
    abi = File.basename(File.dirname(bucket_file))

    native_spec = gemspec.dup
    native_spec.platform = Gem::Platform.new(platform_str)
    native_spec.required_ruby_version = "~> #{abi}.0"
    native_spec.extensions = []
    native_spec.files = (gemspec.files + [bucket_file]).uniq

    gem_filename = Gem::Package.build(native_spec, content_addressable: true)
    mv gem_filename, "pkg/ca/#{gem_filename}"
    puts "\nBuilt pkg/ca/#{gem_filename} for #{platform_str}, Ruby ABI #{abi}"
  end
end

desc "Build content-addressable native gems for the current platform using only the currently " \
     "active Ruby (local single-Ruby dev convenience, mirrors native:build)"
task "native:build_ca" => ["native:compile", "native:package_ca"]
