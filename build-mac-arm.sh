xcode-select --install

brew update
brew install python pkg-config boost glib glibmm@2.66 gtk+ libsndfile libarchive liblo taglib vamp-plugin-sdk lv2 jack aubio fftw gsl meson ninja
brew install rubberband fftw aubio libusb lilv suil serd sord sratom lrdf gtkmm


export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig:/opt/homebrew/opt/libarchive/lib/pkgconfig:$PKG_CONFIG_PATH"
export CPATH="/opt/homebrew/include"
export LIBRARY_PATH="/opt/homebrew/lib"


# Option A: Run waf explicitly using python3
python3 ./waf configure --arm64
python3 ./waf -j$(sysctl -n hw.logicalcpu)

# Option B: Or create a symlink in Homebrew's bin so 'python' works everywhere (including inside ./ardev)
ln -s $(which python3) /opt/homebrew/bin/python


./waf configure --arm64

./waf -j$(sysctl -n hw.logicalcpu)

cd gtk2_ardour
./ardev

