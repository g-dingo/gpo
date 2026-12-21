# Adapted 2026-12-15 from Arniiiii/gyou (see the adjacent LICENSE).
# https://github.com/Arniiiii/gyou/blob/61c44262f42d06113b137da939f67bf8064c39c0/conan_local_packages/corral/conanfile.py
# Use a checksum-verified archive of the same commit and trim unused options.
from conan import ConanFile
from conan.tools.cmake import CMakeToolchain, CMake, cmake_layout
from conan.tools.files import copy, get
from conan.tools.build import check_min_cppstd
import os


class corralRecipe(ConanFile):
    name = "corral"
    version = "0.20260227"

    # Binary configuration
    settings = "os", "compiler", "build_type", "arch"

    def validate(self):
        check_min_cppstd(self, 20)

    def layout(self):
        cmake_layout(self)

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["SKIP_TESTS"] = True
        tc.cache_variables["SKIP_EXAMPLES"] = True
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def source(self):
        get(self,
            "https://codeload.github.com/hudson-trading/corral/tar.gz/fcec393513e52fb47c1465fdf5e7ff019a640e93",
            filename="corral.tar.gz", strip_root=True,
            sha256="2c776bb3cd3cefd87a45b60761355f4b996b093f1b12ff25d0228a0b44d4db07")

    def package(self):
        cmake = CMake(self)
        cmake.install()
        copy(self, "COPYING", self.source_folder, os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        # For header-only packages, libdirs and bindirs are not used
        # so it's necessary to set those as empty.
        self.cpp_info.bindirs = []
        self.cpp_info.libdirs = []
        self.cpp_info.set_property("cmake_file_name", "corral")
        self.cpp_info.set_property("cmake_target_name", "corral::corral")
        self.cpp_info.set_property("pkg_config_name", "corral")

    def package_id(self):
        self.info.clear()
