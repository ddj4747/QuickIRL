#include <CertificateManager.h>

#include <cerrno>
#include <cstdio>

#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>

#include <ctime>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <memory>
#include <sstream>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

std::mutex CertificateManager::s_mutex;

std::string CertificateManager::openSSLError() {
	const unsigned long error = ERR_get_error();
	ERR_clear_error();
	if (error == 0) {
		return "unknown OpenSSL error";
	}

	char buffer[256];
	ERR_error_string_n(error, buffer, sizeof(buffer));
	return buffer;
}

std::string CertificateManager::displayPath(const std::filesystem::path &path) {
	const auto utf8 = path.u8string();
	return {reinterpret_cast<const char *>(utf8.data()), utf8.size()};
}

bool CertificateManager::readFileBytes(const std::filesystem::path &path, std::string &out) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return false;
	}

	out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	return true;
}

bool CertificateManager::writeBioToFile(BIO *bio, const std::filesystem::path &path, const bool privateKey) {
	char *data = nullptr;
	const long size = BIO_get_mem_data(bio, &data);
	if (size < 0 || (size > 0 && !data)) {
		std::fprintf(stderr, "CertificateManager: failed to read PEM buffer (%s)\n", openSSLError().c_str());
		return false;
	}

	std::error_code error;
	if (path.has_parent_path()) {
		std::filesystem::create_directories(path.parent_path(), error);
	}
	if (error) {
		std::fprintf(stderr, "CertificateManager: failed to create directory for '%s' (%s)\n",
			     displayPath(path).c_str(), error.message().c_str());
		return false;
	}

#ifndef _WIN32
	const mode_t mode = privateKey ? 0600 : 0644;
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, mode);
	if (fd < 0) {
		std::fprintf(stderr, "CertificateManager: failed to open '%s' for writing\n",
			     displayPath(path).c_str());
		return false;
	}

	long written = 0;
	while (written < size) {
		const ssize_t count = write(fd, data + written, static_cast<size_t>(size - written));
		if (count < 0) {
			if (errno == EINTR) {
				continue;
			}
			close(fd);
			return false;
		}
		if (count == 0) {
			close(fd);
			return false;
		}

		written += count;
	}

	if (fsync(fd) != 0) {
		close(fd);
		return false;
	}

	return close(fd) == 0;
#else
	(void)privateKey;
	std::ofstream file(path, std::ios::binary | std::ios::trunc);
	if (!file) {
		std::fprintf(stderr, "CertificateManager: failed to open '%s' for writing\n",
			     displayPath(path).c_str());
		return false;
	}

	file.write(data, size);
	file.flush();
	file.close();
	if (!file) {
		std::fprintf(stderr, "CertificateManager: failed to write '%s'\n", displayPath(path).c_str());
		return false;
	}

	return true;
#endif
}

CertificateManager::X509Ptr CertificateManager::readCertificate(const std::filesystem::path &path) {
	std::string contents;
	if (!readFileBytes(path, contents)) {
		return {nullptr, X509_free};
	}

	const BioPtr bio(BIO_new_mem_buf(contents.data(), static_cast<int>(contents.size())), BIO_free);
	if (!bio) {
		ERR_clear_error();
		return {nullptr, X509_free};
	}

	X509Ptr cert(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), X509_free);
	if (!cert) {
		ERR_clear_error();
	}
	return cert;
}

CertificateManager::EvpPkeyPtr CertificateManager::readPrivateKey(const std::filesystem::path &path) {
	std::string contents;
	if (!readFileBytes(path, contents)) {
		return {nullptr, EVP_PKEY_free};
	}

	const BioPtr bio(BIO_new_mem_buf(contents.data(), static_cast<int>(contents.size())), BIO_free);
	if (!bio) {
		ERR_clear_error();
		return {nullptr, EVP_PKEY_free};
	}

	EvpPkeyPtr key(PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
	if (!key) {
		ERR_clear_error();
	}
	return key;
}

bool CertificateManager::isCertificateTimeValid(const X509 *certificate) {
	if (!certificate) {
		return false;
	}

	const time_t now = time(nullptr);
	const int notBefore = ASN1_TIME_cmp_time_t(X509_get0_notBefore(certificate), now);
	const int notAfter =
		ASN1_TIME_cmp_time_t(X509_get0_notAfter(certificate), now + CERTIFICATE_MINIMAL_TIME_LEFT_SECONDS);
	return (notBefore == -1 || notBefore == 0) && notAfter == 1;
}

bool CertificateManager::setRandomSerialNumber(X509 *certificate) {
	const BignumPtr serial(BN_new(), BN_free);
	return serial && BN_rand(serial.get(), SERIAL_NUMBER_BITS, BN_RAND_TOP_ONE, BN_RAND_BOTTOM_ANY) == 1 &&
	       BN_to_ASN1_INTEGER(serial.get(), X509_get_serialNumber(certificate)) != nullptr;
}

bool CertificateManager::setSubjectAndIssuer(X509 *certificate) {
	const X509NamePtr name(X509_NAME_new(), X509_NAME_free);
	if (!name) {
		return false;
	}

	const auto addEntry = [&name](const char *field, const char *value) {
		return X509_NAME_add_entry_by_txt(name.get(), field, MBSTRING_ASC,
						  reinterpret_cast<const unsigned char *>(value), -1, -1, 0) == 1;
	};

	return addEntry("C", "PL") && addEntry("O", "OBS Toolkit") && addEntry("CN", "localhost") &&
	       X509_set_subject_name(certificate, name.get()) == 1 &&
	       X509_set_issuer_name(certificate, name.get()) == 1;
}

bool CertificateManager::addExtensions(X509 *certificate) {
	X509V3_CTX context;
	X509V3_set_ctx_nodb(&context);
	X509V3_set_ctx(&context, certificate, certificate, nullptr, nullptr, 0);

	auto addExt = [&](const int nid, const char *value) {
		X509_EXTENSION *ext = X509V3_EXT_conf_nid(nullptr, &context, nid, value);
		const bool added = ext && X509_add_ext(certificate, ext, -1) == 1;
		X509_EXTENSION_free(ext);
		return added;
	};

	return addExt(NID_basic_constraints, "critical,CA:FALSE") &&
	       addExt(NID_key_usage, "critical,digitalSignature,keyEncipherment") &&
	       addExt(NID_ext_key_usage, "serverAuth") &&
	       addExt(NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1,IP:::1");
}

std::string CertificateManager::toHex(const unsigned char *data, const unsigned int length) {
	std::ostringstream stream;
	stream << std::hex << std::setfill('0');
	for (unsigned int i = 0; i < length; ++i) {
		stream << std::setw(2) << static_cast<int>(data[i]);
	}
	return stream.str();
}

bool CertificateManager::generateCertificateLocked(const std::filesystem::path &privateKeyPath,
						   const std::filesystem::path &certificatePath) {
	const EvpPkeyPtr privateKey(EVP_EC_gen("P-256"), EVP_PKEY_free);
	if (!privateKey) {
		std::fprintf(stderr, "CertificateManager: failed to generate EC key (%s)\n", openSSLError().c_str());
		return false;
	}

	const X509Ptr certificate(X509_new(), X509_free);
	if (!certificate || X509_set_version(certificate.get(), X509_VERSION_3) != 1 ||
	    !setRandomSerialNumber(certificate.get()) ||
	    !X509_gmtime_adj(X509_getm_notBefore(certificate.get()), -CERTIFICATE_CLOCK_SKEW_SECONDS) ||
	    !X509_gmtime_adj(X509_getm_notAfter(certificate.get()), CERTIFICATE_LIFETIME_SECONDS) ||
	    X509_set_pubkey(certificate.get(), privateKey.get()) != 1 || !setSubjectAndIssuer(certificate.get()) ||
	    !addExtensions(certificate.get())) {
		std::fprintf(stderr, "CertificateManager: failed to build certificate (%s)\n", openSSLError().c_str());
		return false;
	}

	if (X509_sign(certificate.get(), privateKey.get(), EVP_sha256()) <= 0) {
		std::fprintf(stderr, "CertificateManager: failed to sign certificate (%s)\n", openSSLError().c_str());
		return false;
	}

	const BioPtr keyBio(BIO_new(BIO_s_mem()), BIO_free);
	const BioPtr certificateBio(BIO_new(BIO_s_mem()), BIO_free);
	if (!keyBio || !certificateBio ||
	    PEM_write_bio_PrivateKey(keyBio.get(), privateKey.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
	    PEM_write_bio_X509(certificateBio.get(), certificate.get()) != 1) {
		std::fprintf(stderr, "CertificateManager: failed to encode PEM (%s)\n", openSSLError().c_str());
		return false;
	}

	unsigned char random[16];
	if (RAND_bytes(random, sizeof(random)) != 1) {
		ERR_clear_error();
		return false;
	}

	const std::string suffix = ".tmp-" + toHex(random, sizeof(random));
	std::filesystem::path temporaryKey = privateKeyPath;
	std::filesystem::path temporaryCertificate = certificatePath;
	temporaryKey += suffix;
	temporaryCertificate += suffix;

	const bool written = writeBioToFile(keyBio.get(), temporaryKey, true) &&
			     writeBioToFile(certificateBio.get(), temporaryCertificate);
	bool replaced = false;

	// If only the key is replaced, the pair no longer matches and ensureValidCertificate() regenerates it.
	if (written) {
#ifdef _WIN32
		constexpr DWORD flags = MOVEFILE_REPLACE_EXISTING;
		replaced = MoveFileExW(temporaryKey.c_str(), privateKeyPath.c_str(), flags) &&
			   MoveFileExW(temporaryCertificate.c_str(), certificatePath.c_str(), flags);
#else
		std::error_code error;
		std::filesystem::rename(temporaryKey, privateKeyPath, error);
		if (!error) {
			std::filesystem::rename(temporaryCertificate, certificatePath, error);
		}
		replaced = !error;
#endif
	}

	std::error_code ignored;
	std::filesystem::remove(temporaryKey, ignored);
	std::filesystem::remove(temporaryCertificate, ignored);

	return replaced;
}

bool CertificateManager::ensureValidCertificate(const std::filesystem::path &privateKeyPath,
						const std::filesystem::path &certificatePath) {
	std::lock_guard lock(s_mutex);

	const X509Ptr certificate = readCertificate(certificatePath);
	if (certificate && isCertificateTimeValid(certificate.get())) {
		const EvpPkeyPtr key = readPrivateKey(privateKeyPath);
		if (key && X509_check_private_key(certificate.get(), key.get()) == 1) {
			return true;
		}
		ERR_clear_error();
	}

	return generateCertificateLocked(privateKeyPath, certificatePath);
}

bool CertificateManager::generateCertificate(const std::filesystem::path &privateKeyPath,
					     const std::filesystem::path &certificatePath) {
	std::lock_guard lock(s_mutex);
	return generateCertificateLocked(privateKeyPath, certificatePath);
}

bool CertificateManager::isCertificateValid(const std::filesystem::path &certificatePath) {
	std::lock_guard lock(s_mutex);
	const X509Ptr certificate = readCertificate(certificatePath);
	return isCertificateTimeValid(certificate.get());
}

bool CertificateManager::isPrivateKeyValid(const std::filesystem::path &privateKeyPath) {
	std::lock_guard lock(s_mutex);
	return readPrivateKey(privateKeyPath) != nullptr;
}

bool CertificateManager::keysMatch(const std::filesystem::path &privateKeyPath,
				   const std::filesystem::path &certificatePath) {
	std::lock_guard lock(s_mutex);

	const X509Ptr certificate = readCertificate(certificatePath);
	const EvpPkeyPtr key = readPrivateKey(privateKeyPath);
	if (!certificate || !key) {
		return false;
	}

	const bool match = X509_check_private_key(certificate.get(), key.get()) == 1;
	if (!match) {
		ERR_clear_error();
	}
	return match;
}

std::string CertificateManager::getCertificateFingerprint(const std::filesystem::path &certificatePath) {
	std::lock_guard lock(s_mutex);

	const X509Ptr certificate = readCertificate(certificatePath);
	if (!certificate) {
		return {};
	}

	unsigned char digest[EVP_MAX_MD_SIZE]{};
	unsigned int digestLength = 0;
	if (X509_digest(certificate.get(), EVP_sha256(), digest, &digestLength) != 1 || digestLength == 0) {
		ERR_clear_error();
		return {};
	}

	return toHex(digest, digestLength);
}
