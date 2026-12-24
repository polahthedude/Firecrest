// Prints what the game's own key exchange makes of two fixed requests, for tests/test_net_vectors.hpp (test_key_exchange):
//     java -cp "<the class path run.py uses>" tools/real_server/KeyVectors.java
import java.math.BigInteger;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.PrivateKey;
import java.security.PublicKey;
import java.security.spec.NamedParameterSpec;
import java.security.spec.XECPrivateKeySpec;
import java.security.spec.XECPublicKeySpec;
import java.util.HexFormat;
import net.minecraft.util.crypto.PublicPeerInfo;
import net.minecraft.util.crypto.SessionCommonInfo;
import net.minecraft.util.crypto.SessionKeyExchange;
import net.minecraft.util.crypto.StreamCryptoUtils;

public class KeyVectors {
    static KeyPair pair(int seed) throws Exception {
        byte[] secret = new byte[32];
        for (int i = 0; i < 32; i++) secret[i] = (byte) (seed * 31 + i * 7);
        KeyFactory keys = KeyFactory.getInstance("X25519");
        PrivateKey own = keys.generatePrivate(new XECPrivateKeySpec(NamedParameterSpec.X25519, secret));
        PublicKey base = keys.generatePublic(new XECPublicKeySpec(NamedParameterSpec.X25519, BigInteger.valueOf(9)));
        var agreement = javax.crypto.KeyAgreement.getInstance("X25519");
        agreement.init(own);
        agreement.doPhase(base, true);
        byte[] u = agreement.generateSecret();  // (little-endian)
        for (int i = 0; i < 16; i++) { byte t = u[i]; u[i] = u[31 - i]; u[31 - i] = t; }
        return new KeyPair(keys.generatePublic(new XECPublicKeySpec(NamedParameterSpec.X25519, new BigInteger(1, u))), own);
    }

    public static void main(String[] a) throws Exception {
        HexFormat hex = HexFormat.of();
        String[] names = {"Steve", "Viewer_16_letter"};
        long[] salts = {0x0123456789ABCDEFL, -7L};
        for (int i = 0; i < 2; i++) {
            KeyPair server = pair(3 + i), client = pair(90 + i);
            var info = new SessionCommonInfo(779, salts[i], i == 0);
            var exchange = new SessionKeyExchange(info, SessionKeyExchange.DEFAULT_CLIENT_SIDE, names[i], client);
            var keys = exchange.createSessionKeys(new PublicPeerInfo(server.getPublic(), "server"));
            var side = SessionKeyExchange.DEFAULT_CLIENT_SIDE;
            byte[] proof = keys.computeIntegrityDigest();
            var ivs = new StreamCryptoUtils.IVGenerator(proof).generatePair();
            byte[] secret = ((java.security.interfaces.XECPrivateKey) client.getPrivate()).getScalar().get();
            System.out.printf("    {%dLL, %b, \"%s\", \"%s\",%n     \"%s\", \"%s\",%n     \"%s\", \"%s\",%n     \"%s\", \"%s\", \"%s\", \"%s\"},%n", salts[i], i == 0, names[i],
                hex.formatHex(server.getPublic().getEncoded()), hex.formatHex(secret), hex.formatHex(client.getPublic().getEncoded()), hex.formatHex(proof), keys.computeKeysAuthenticationDigest(),
                hex.formatHex(keys.inboundStreamKey(side).getEncoded()), hex.formatHex(keys.outboundStreamKey(side).getEncoded()),
                hex.formatHex(ivs.serverToClient().getIV()), hex.formatHex(ivs.clientToServer().getIV()));
        }
    }
}
