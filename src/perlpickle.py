"""Enable the standard pickle module to serialize Perl references."""

import binascii
import copyreg
import pickle

import perl


def _dumps_hex(value):
    return binascii.hexlify(pickle.dumps(value, protocol=pickle.HIGHEST_PROTOCOL)).decode("ascii")


def _loads_hex(text):
    return pickle.loads(bytes.fromhex(text))


def _configure_storable():
    # MULTI_PERL interpreters each own their Perl globals.
    if perl.defined("Python::Object::_pyperl_freeze"):
        return
    perl.require("Storable")
    perl.get_ref("$Python::Object::pickle_dumps", create=True).__value__ = _dumps_hex
    perl.get_ref("$Python::Object::pickle_loads", create=True).__value__ = _loads_hex
    perl.eval("""
        package Python::Object;

        sub STORABLE_freeze {
            my ($self) = @_;
            return Python::funcall($pickle_dumps, $self);
        }

        sub STORABLE_thaw {
            my ($self, $cloning, $payload) = @_;
            my $donor = Python::object(Python::funcall($pickle_loads, $payload));
            Python::PyO_transplant($self, $donor);
            return;
        }

        sub _pyperl_freeze { unpack('H*', Storable::nfreeze($_[0])) }
        sub _pyperl_thaw { Storable::thaw(pack('H*', $_[0])) }
    """)


def perl_restore(frozen):
    _configure_storable()
    if isinstance(frozen, bytes):
        frozen = frozen.hex()
    return perl.call("Python::Object::_pyperl_thaw", frozen)


def perl_reduce(value):
    _configure_storable()
    return perl_restore, (perl.call("Python::Object::_pyperl_freeze", value),)


copyreg.pickle(type(perl.get_ref("$")), perl_reduce)
