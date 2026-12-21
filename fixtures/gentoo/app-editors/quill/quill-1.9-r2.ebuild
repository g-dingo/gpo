EAPI=8
inherit paper
DESCRIPTION="Small editor for notes & letters"
HOMEPAGE="https://example.org/quill"
LICENSE="MIT"
SLOT="0"
KEYWORDS="amd64 ~arm64 -x86"
IUSE="+gtk"
RDEPEND="gtk? ( >=dev-libs/ink-1 )"
